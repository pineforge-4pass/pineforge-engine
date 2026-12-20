#!/usr/bin/env python3
"""Property and fenced-tail controls for the real lane CMake checker.

Each case copies the checker into a temporary repository and invokes its
normal entry point. PF_LANES_CMAKE_D_CHECKER can name the previous checker
for lab fail-before evidence. Each fence refusal first checks a legal fenced
write, so the old blanket tail refusal cannot satisfy the negative controls.
"""
from __future__ import annotations

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

import check_lanes_cmake_d
import ci_preflight


ROOT = Path(__file__).resolve().parent.parent
CHECKER = Path(os.environ.get(
    'PF_LANES_CMAKE_D_CHECKER', ROOT / 'scripts' / 'check_lanes_cmake_d.py'))
REGISTRATION = ('add_test(NAME test_lane_property COMMAND ${Python3_EXECUTABLE} '
                '-B ${PROJECT_SOURCE_DIR}/scripts/check_lanes_cmake_d.py)\n')
FIXTURES = ROOT / 'scripts' / 'fixtures' / 'lanes_cmake_d'
INCLUDE_LOOP = '''# Sorted per-lane registrations.
file(GLOB LANE_CMAKE CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/lanes.d/*.cmake")
list(SORT LANE_CMAKE)
foreach(lane_file IN LISTS LANE_CMAKE)
    include("${lane_file}")
endforeach()
'''


def declared_inputs(paths) -> None:
    paths = [Path(os.path.abspath(path)) for path in paths]
    print('Lane checker control inputs:\n' + '\n'.join(map(str, paths)), flush=True)
    protected = tuple(Path.home() / name for name in (
        '.config/zsh/keys', '.ssh', '.aws', '.codex', '.config/pineforge'))

    def refuse(path):
        if path.name.endswith('.env') or any(
                path == prefix or prefix in path.parents for prefix in protected):
            raise AssertionError(f'refusing protected input: {path}')

    for path in paths:
        refuse(path)
        refuse(path.resolve())


class CMakeControls(unittest.TestCase):
    def setUp(self) -> None:
        declared_inputs([CHECKER, ROOT / 'tests' / 'lanes.d' / 'README.md',
                         *sorted(FIXTURES.glob('*.cmake'))])
        temporary = tempfile.TemporaryDirectory(prefix='cmake-properties-')
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        scripts = self.root / 'scripts'
        scripts.mkdir()
        self.checker = scripts / 'check_lanes_cmake_d.py'
        shutil.copyfile(CHECKER, self.checker)
        lanes = self.root / 'tests' / 'lanes.d'
        lanes.mkdir(parents=True)
        self.lane = lanes / 'property-control.cmake'
        shutil.copyfile(ROOT / 'tests' / 'lanes.d' / 'README.md', lanes / 'README.md')
        self.cmake = self.root / 'tests' / 'CMakeLists.txt'
        self.cmake.write_text(INCLUDE_LOOP)

    def run_checker(self) -> subprocess.CompletedProcess:
        declared_inputs([self.checker, self.cmake, self.lane.parent / 'README.md',
                         *sorted(self.lane.parent.glob('*.cmake')),
                         *sorted(self.cmake.parent.glob('*.cpp'))])
        return subprocess.run([sys.executable, '-B', str(self.checker)],
                              cwd=self.root, capture_output=True, text=True)


class SliceSourceControls(CMakeControls):
    PROGRAM = 'test_slice_program'

    def setUp(self) -> None:
        super().setUp()
        original = ROOT / 'tests' / 'test_open_report_rows_flat.cpp'
        declared_inputs([original])
        self.source = self.cmake.parent / f'{self.PROGRAM}.cpp'
        self.source.write_text(original.read_text())

    def assert_slices_pass(self) -> None:
        # expectation corrected: 4 -> 8, because the copied program now has eight slices.
        self.lane.write_text(''.join(
            f'add_test(NAME {self.PROGRAM}_slice_{index}\n'
            f'    COMMAND {self.PROGRAM} --slice {index}/8)\n'
            for index in range(1, 9)))
        result = self.run_checker()
        self.assertEqual(0, result.returncode, result.stdout + result.stderr)

    def assert_registration_refused(self, row: str, command: str, reason: str) -> None:
        self.lane.write_text(f'add_test(NAME {row} COMMAND {command})\n')
        result = self.run_checker()
        output = result.stdout + result.stderr
        self.assertEqual(1, result.returncode, output)
        self.assertIn(f'{self.lane}:1:', output)
        self.assertIn(reason, output)
        self.assertNotIn('Traceback', output)

    def test_slice_rows_share_the_program_source(self) -> None:
        self.assert_slices_pass()
        self.assertEqual([self.source], sorted(self.cmake.parent.glob('*.cpp')))

    def test_slice_program_must_have_a_source(self) -> None:
        self.assert_slices_pass()
        self.assert_registration_refused(
            'missing_program_slice_1', 'missing_program --slice 1/4',
            "slice program 'missing_program' has no tests/missing_program.cpp")

    def test_slice_index_must_be_in_the_program_range(self) -> None:
        self.assert_slices_pass()
        for index in (0, 9):
            with self.subTest(index=index):
                self.assert_registration_refused(
                    f'{self.PROGRAM}_slice_{index}',
                    f'{self.PROGRAM} --slice {index}/8',
                    f'slice index {index} is outside 1..8')

    def test_plain_unknown_name_still_needs_its_own_source(self) -> None:
        self.assert_slices_pass()
        self.assert_registration_refused(
            'unknown_program', f'{self.PROGRAM} --slice 1/8',
            "registered name 'unknown_program' has no tests/unknown_program.cpp")

    def test_slice_command_must_match_the_name_and_program(self) -> None:
        self.assert_slices_pass()
        for command in (
                'other_program --slice 1/8',
                f'{self.PROGRAM} --slice 2/8',
                f'{self.PROGRAM} --slice 1/3',
                self.PROGRAM):
            with self.subTest(command=command):
                self.assert_registration_refused(
                    f'{self.PROGRAM}_slice_1', command,
                    f'slice command must be {self.PROGRAM} --slice 1/8')

    def test_program_must_parse_and_apply_the_slice(self) -> None:
        self.assert_slices_pass()
        original = self.source.read_text()
        for old, new in (
                ('"--slice"', '"--select"'),
                ('if (slice != 0 && branch.slice != slice) continue;',
                 'if (false) continue;'),
                ("argv[2][2] != '0' + kSliceCount", 'false')):
            with self.subTest(old=old):
                self.assertIn(old, original)
                self.source.write_text(original.replace(old, new, 1))
                self.assert_registration_refused(
                    f'{self.PROGRAM}_slice_1', f'{self.PROGRAM} --slice 1/8',
                    'does not define supported --slice selection')


class LanePropertyControls(CMakeControls):
    def run_check(self, statement: str) -> subprocess.CompletedProcess:
        self.lane.write_text(REGISTRATION + statement + '\n')
        return self.run_checker()

    def assert_refused(self, statement: str, reason: str) -> None:
        result = self.run_check(statement)
        output = result.stdout + result.stderr
        self.assertEqual(1, result.returncode, output)
        self.assertIn(f'{self.lane}:2:', output)
        self.assertIn(reason, output)

    def test_set_target_properties_is_refused(self) -> None:
        self.assert_refused(
            'set_target_properties(pineforge PROPERTIES ENABLE_EXPORTS ON)',
            'set_target_properties')

    def test_environment_is_refused(self) -> None:
        self.assert_refused(
            'set_tests_properties(test_lane_property PROPERTIES ENVIRONMENT "INPUT=fixture")',
            'ENVIRONMENT')

    def test_working_directory_is_refused(self) -> None:
        self.assert_refused(
            'set_tests_properties(test_lane_property PROPERTIES WORKING_DIRECTORY fixture)',
            'WORKING_DIRECTORY')

    def test_environment_modification_is_refused(self) -> None:
        self.assert_refused(
            'set_tests_properties(test_lane_property PROPERTIES '
            'ENVIRONMENT_MODIFICATION "INPUT=set:fixture")',
            'ENVIRONMENT_MODIFICATION')

    def test_unknown_property_is_refused(self) -> None:
        self.assert_refused('set_tests_properties(test_lane_property PROPERTIES FOO bar)',
                            'FOO')

    def test_all_allowed_properties_pass(self) -> None:
        for keys in (('LABELS', 'SKIP_RETURN_CODE', 'RUN_SERIAL', 'DEPENDS'),
                     ('labels', 'skip_return_code', 'run_serial', 'depends')):
            with self.subTest(keys=keys):
                result = self.run_check(
                    'set_tests_properties(test_lane_property PROPERTIES '
                    f'{keys[0]} "ENVIRONMENT WORKING_DIRECTORY; example" '
                    f'{keys[1]} 77 {keys[2]} TRUE '
                    f'{keys[3]} [=[setup; teardown]=])')
                self.assertEqual(0, result.returncode, result.stdout + result.stderr)
                self.assertIn('CMake lane directory is valid', result.stdout)

    def test_missing_property_pair_is_refused(self) -> None:
        self.assert_refused('set_tests_properties(test_lane_property PROPERTIES)',
                            'needs at least one key/value pair')

    def test_odd_property_count_is_refused(self) -> None:
        self.assert_refused('set_tests_properties(test_lane_property PROPERTIES LABELS fast TIMEOUT)',
                            'key/value pairs')

    def test_refused_key_after_allowed_pairs_is_caught(self) -> None:
        self.assert_refused(
            'set_tests_properties(test_lane_property PROPERTIES '
            'LABELS fast TIMEOUT 30 ENVIRONMENT "INPUT=fixture")', 'ENVIRONMENT')

    def test_quoted_and_bracketed_keys_cannot_hide_environment(self) -> None:
        for key in ('"environment"', '[=[Environment]=]'):
            with self.subTest(key=key):
                self.assert_refused(
                    f'set_tests_properties(test_lane_property PROPERTIES {key} "INPUT=fixture")',
                    'ENVIRONMENT')

    def test_unquoted_list_cannot_hide_environment(self) -> None:
        self.assert_refused(
            'set_tests_properties(test_lane_property PROPERTIES LABELS fast;ENVIRONMENT;INPUT=fixture)',
            'ENVIRONMENT')

    def test_bracketed_value_is_one_literal_argument(self) -> None:
        result = self.run_check('''set_tests_properties(test_lane_property PROPERTIES LABELS [=[
ENVIRONMENT # literal label text, with a ) and an (
set_target_properties(literal PROPERTIES FOO bar)
]=] RUN_SERIAL TRUE)''')
        self.assertEqual(0, result.returncode, result.stdout + result.stderr)
        self.assertIn('CMake lane directory is valid', result.stdout)

    def test_unquoted_expansion_cannot_inject_property_keys(self) -> None:
        self.assert_refused(
            'set_tests_properties(test_lane_property PROPERTIES LABELS ${lane_properties})',
            'unquoted property expansion')

    def test_quoted_expansion_is_one_property_value(self) -> None:
        result = self.run_check(
            'set_tests_properties(test_lane_property PROPERTIES LABELS "${lane_properties}")')
        self.assertEqual(0, result.returncode, result.stdout + result.stderr)
        self.assertIn('CMake lane directory is valid', result.stdout)

    def test_foreign_test_properties_are_refused_in_a_lane_file(self) -> None:
        self.cmake.write_text(
            'add_test(NAME test_main COMMAND ${Python3_EXECUTABLE} main.py)\n'
            + INCLUDE_LOOP)
        (self.lane.parent / 'other.cmake').write_text(
            'add_test(NAME test_other COMMAND ${Python3_EXECUTABLE} other.py)\n')
        result = self.run_check(
            'set_tests_properties(test_lane_property PROPERTIES RUN_SERIAL TRUE)')
        self.assertEqual(0, result.returncode, result.stdout + result.stderr)
        for name in ('test_main', 'test_other'):
            for properties in ('TIMEOUT 30', 'SKIP_RETURN_CODE 1', 'LABELS "slow"'):
                with self.subTest(name=name, properties=properties):
                    self.assert_refused(
                        f'set_tests_properties({name} PROPERTIES {properties})',
                        'is not owned by')

    def test_only_receipt_skip_return_code_is_allowed(self) -> None:
        result = self.run_check(
            'set_tests_properties(test_lane_property PROPERTIES SKIP_RETURN_CODE 77)')
        self.assertEqual(0, result.returncode, result.stdout + result.stderr)
        for value in ('0', '1', '-1', '"${skip_code}"'):
            with self.subTest(value=value):
                self.assert_refused(
                    f'set_tests_properties(test_lane_property PROPERTIES SKIP_RETURN_CODE {value})',
                    'SKIP_RETURN_CODE must be 77')


class ModuleProfileControls(CMakeControls):
    """H2-3: a plain interpreter must never load an instrumented MODULE."""

    GUARD = 'NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE'
    ROW = ('add_test(NAME test_module_python COMMAND ${Python3_EXECUTABLE} '
           '-B -m pytest fixture.py --module $<TARGET_FILE:fixture_module>)\n')
    MODULE = 'add_library(fixture_module MODULE fixture.cpp)\n'

    def check_inputs(self, row: str, module: str, extra: str = '') -> subprocess.CompletedProcess:
        self.lane.write_text(row)
        self.cmake.write_text(
            INCLUDE_LOOP
            + '# --- lane property-control begin ---\n'
            + module + extra
            + '# --- lane property-control end ---\n')
        return self.run_checker()

    def assert_module_refused(self, row: str, module: str, extra: str = '') -> None:
        positive = self.check_inputs(
            self.ROW, f'if({self.GUARD})\n{self.MODULE}endif()\n')
        self.assertEqual(0, positive.returncode, positive.stdout + positive.stderr)
        result = self.check_inputs(row, module, extra)
        output = result.stdout + result.stderr
        self.assertEqual(1, result.returncode, output)
        self.assertIn('MODULE fixture_module reaches Python row test_module_python', output)
        self.assertIn('NOT PINEFORGE_ENABLE_SANITIZERS AND NOT PINEFORGE_ENABLE_COVERAGE', output)

    def test_lane_python_module_without_profile_fence_is_refused(self) -> None:
        self.assert_module_refused(self.ROW, self.MODULE)

    def test_module_or_row_guard_excludes_both_instrumented_profiles(self) -> None:
        for row, module in (
                (self.ROW, f'if({self.GUARD})\n{self.MODULE}endif()\n'),
                (f'if({self.GUARD})\n{self.ROW}endif()\n', self.MODULE),
                ('if(NOT PINEFORGE_ENABLE_SANITIZERS)\n'
                 'if(NOT PINEFORGE_ENABLE_COVERAGE)\n'
                 + self.ROW + 'endif()\nendif()\n', self.MODULE),
                (self.ROW,
                 'if(PINEFORGE_ENABLE_SANITIZERS OR PINEFORGE_ENABLE_COVERAGE)\n'
                 'else()\n' + self.MODULE + 'endif()\n')):
            with self.subTest(row=row, module=module):
                result = self.check_inputs(row, module)
                self.assertEqual(0, result.returncode, result.stdout + result.stderr)

    def test_partial_or_disjunctive_profile_guard_is_refused(self) -> None:
        for guard in ('NOT PINEFORGE_ENABLE_SANITIZERS',
                      'NOT PINEFORGE_ENABLE_COVERAGE',
                      'NOT PINEFORGE_ENABLE_SANITIZERS OR NOT PINEFORGE_ENABLE_COVERAGE',
                      f'({self.GUARD}) OR UNIX'):
            with self.subTest(guard=guard):
                self.assert_module_refused(
                    f'if({guard})\n{self.ROW}endif()\n', self.MODULE)

    def test_mixed_and_or_is_left_to_right(self) -> None:
        # NOT binds before logical operators; parentheses keep their grouping.
        for guard in (
                f'{self.GUARD} AND APPLE',
                'NOT (PINEFORGE_ENABLE_SANITIZERS OR PINEFORGE_ENABLE_COVERAGE)'):
            for row, module in (
                    (f'if({guard})\n{self.ROW}endif()\n', self.MODULE),
                    (self.ROW, f'if({guard})\n{self.MODULE}endif()\n')):
                with self.subTest(guard=guard, row=row, module=module):
                    result = self.check_inputs(row, module)
                    self.assertEqual(0, result.returncode, result.stdout + result.stderr)

        mixed = ('PINEFORGE_ENABLE_SANITIZERS OR PINEFORGE_ENABLE_COVERAGE '
                 'OR APPLE AND PINEFORGE_FORCE_PY')
        for row, module in (
                (self.ROW, f'if({mixed})\nelse()\n{self.MODULE}endif()\n'),
                (f'if(NOT ({mixed}))\n{self.ROW}endif()\n', self.MODULE)):
            with self.subTest(row=row, module=module):
                # CMake folds ((S OR C) OR APPLE) AND FORCE_PY: when FORCE_PY
                # is false, both paths can load the module with sanitizers on.
                self.assert_module_refused(row, module)

    def test_else_and_elseif_do_not_inherit_the_previous_guard(self) -> None:
        for branch in ('else()', 'elseif(UNIX)'):
            with self.subTest(branch=branch):
                self.assert_module_refused(
                    self.ROW,
                    f'if({self.GUARD})\n{branch}\n{self.MODULE}endif()\n')

    def test_environment_property_also_connects_the_module_to_python(self) -> None:
        row = ('add_test(NAME test_module_python COMMAND ${Python3_EXECUTABLE} '
               '-B -m pytest fixture.py)\n')
        for extra in (
                'set_property(TEST test_module_python APPEND PROPERTY ENVIRONMENT '
                '"MODULE=$<TARGET_FILE:fixture_module>")\n',
                'set_tests_properties(test_module_python PROPERTIES ENVIRONMENT '
                '"MODULE=$<TARGET_FILE:fixture_module>")\n'):
            with self.subTest(extra=extra):
                self.assert_module_refused(row, self.MODULE, extra)

    def test_target_file_dir_read_is_joined(self) -> None:
        row = ('add_test(NAME test_module_python COMMAND ${CMAKE_COMMAND} -E env '
               '"M=$<TARGET_FILE_DIR:fixture_module>/x.so" '
               '${Python3_EXECUTABLE} -B -m pytest fixture.py)\n')
        result = self.check_inputs(
            row, f'if({self.GUARD})\n{self.MODULE}endif()\n')
        self.assertEqual(0, result.returncode, result.stdout + result.stderr)
        self.assert_module_refused(row, self.MODULE)

    def test_other_target_file_and_property_reads_are_joined(self) -> None:
        for expression in (
                '$<TARGET_FILE_NAME:fixture_module>',
                '$<TARGET_LINKER_FILE:fixture_module>',
                '$<TARGET_SONAME_FILE:fixture_module>',
                '$<TARGET_PROPERTY:fixture_module,OUTPUT_NAME>'):
            with self.subTest(expression=expression):
                row = self.ROW.replace('$<TARGET_FILE:fixture_module>', expression)
                result = self.check_inputs(
                    f'if({self.GUARD})\n{row}endif()\n', self.MODULE)
                self.assertEqual(0, result.returncode, result.stdout + result.stderr)
                self.assert_module_refused(row, self.MODULE)

    def test_exclude_from_all_before_module_is_a_module(self) -> None:
        for options in ('MODULE EXCLUDE_FROM_ALL', 'EXCLUDE_FROM_ALL MODULE'):
            with self.subTest(options=options):
                module = f'add_library(fixture_module {options} fixture.cpp)\n'
                result = self.check_inputs(
                    self.ROW, f'if({self.GUARD})\n{module}endif()\n')
                self.assertEqual(0, result.returncode, result.stdout + result.stderr)
                self.assert_module_refused(self.ROW, module)

    def test_module_source_name_does_not_change_a_static_library_type(self) -> None:
        for options in ('STATIC', 'EXCLUDE_FROM_ALL STATIC'):
            with self.subTest(options=options):
                result = self.check_inputs(
                    self.ROW, f'add_library(fixture_module {options} fixture.cpp MODULE)\n')
                self.assertEqual(0, result.returncode, result.stdout + result.stderr)

    def test_bare_command_variable_in_lane_is_refused(self) -> None:
        result = self.check_inputs(
            self.ROW, f'if({self.GUARD})\n{self.MODULE}endif()\n')
        self.assertEqual(0, result.returncode, result.stdout + result.stderr)
        # Satisfy the old checker's source-presence lookup, so the negative
        # reaches the invisible command rather than failing fixture setup.
        source = self.cmake.parent / 'test_module_python.cpp'
        declared_inputs([source])
        source.write_text('// Source-presence fixture for the CMake checker.\n')
        prefix = (self.MODULE
                  + 'list(APPEND cmd ${Python3_EXECUTABLE} -B fixture.py '
                  '--module $<TARGET_FILE:fixture_module>)\n')
        for command in ('${cmd}', '"${cmd}"'):
            with self.subTest(command=command):
                self.lane.write_text(
                    f'add_test(NAME test_module_python COMMAND {command})\n')
                self.cmake.write_text(prefix + INCLUDE_LOOP)
                result = self.run_checker()
                output = result.stdout + result.stderr
                self.assertEqual(1, result.returncode, output)
                self.assertIn(f'{self.lane}:1:', output)
                self.assertIn('bare COMMAND variable', output)

    def test_bare_command_variable_in_fence_is_refused(self) -> None:
        result = self.check_inputs(
            self.ROW, f'if({self.GUARD})\n{self.MODULE}endif()\n')
        self.assertEqual(0, result.returncode, result.stdout + result.stderr)
        row = ('add_test(NAME test_module_python COMMAND ${Python3_EXECUTABLE} '
               '-B fixture.py)\n')
        prefix = (self.MODULE
                  + 'list(APPEND cmd ${Python3_EXECUTABLE} -B fixture.py '
                  '--module $<TARGET_FILE:fixture_module>)\n')
        for statement in (
                'add_test(NAME test_module_python COMMAND ${cmd})\n',
                'add_test(NAME test_module_python COMMAND "${cmd}")\n',
                row + 'set_tests_properties(test_module_python PROPERTIES COMMAND "${cmd}")\n',
                row + 'set_property(TEST test_module_python PROPERTY COMMAND "${cmd}")\n'):
            with self.subTest(statement=statement):
                self.lane.write_text(REGISTRATION)
                self.cmake.write_text(
                    prefix + INCLUDE_LOOP
                    + '# --- lane property-control begin ---\n'
                    + statement + '# --- lane property-control end ---\n')
                result = self.run_checker()
                output = result.stdout + result.stderr
                self.assertEqual(1, result.returncode, output)
                self.assertIn(f'{self.cmake}:', output)
                self.assertIn('bare COMMAND variable', output)

    def test_main_file_module_guard_is_also_seen(self) -> None:
        self.lane.write_text(self.ROW)
        for guarded in (True, False):
            with self.subTest(guarded=guarded):
                module = (f'if({self.GUARD})\n{self.MODULE}endif()\n'
                          if guarded else self.MODULE)
                self.cmake.write_text(module + INCLUDE_LOOP)
                result = self.run_checker()
                self.assertEqual(0 if guarded else 1, result.returncode,
                                 result.stdout + result.stderr)
                if not guarded:
                    self.assertIn('MODULE fixture_module reaches Python row', result.stderr)

    def test_exists_wrapped_main_module_requires_profile_guard(self) -> None:
        """H2-3: preserve the same-calc private-fixture and SKIP branches."""
        self.lane.write_text(REGISTRATION)
        fixture = (
            'if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/fixture.cpp")\n'
            + self.MODULE + self.ROW
            + 'else()\n'
            'add_test(NAME test_module_python COMMAND ${CMAKE_COMMAND} -E echo '
            '"SKIP private fixtures not present: fixture.cpp")\n'
            'set_tests_properties(test_module_python PROPERTIES '
            'SKIP_REGULAR_EXPRESSION "^SKIP private fixtures not present: " '
            'LABELS private_fixtures)\n'
            'endif()\n')
        for guarded in (True, False):
            with self.subTest(guarded=guarded):
                guard = 'PINEFORGE_BUILD_SOURCE_LAYER AND PINEFORGE_BUILD_LIVE_RUNNER'
                if guarded:
                    guard += f' AND {self.GUARD}'
                self.cmake.write_text(f'if({guard})\n{fixture}endif()\n' + INCLUDE_LOOP)
                result = self.run_checker()
                output = result.stdout + result.stderr
                self.assertEqual(0 if guarded else 1, result.returncode, output)
                if not guarded:
                    self.assertIn(
                        'MODULE fixture_module reaches Python row test_module_python', output)
                    self.assertIn(self.GUARD, output)

    def test_existing_shared_asan_preload_registration_is_accepted(self) -> None:
        """The live stop-equivalence preload uses SHARED and a command list."""
        self.lane.write_text(REGISTRATION)
        self.cmake.write_text(
            'if(PINEFORGE_BUILD_SOURCE_LAYER AND PINEFORGE_BUILD_LIVE_RUNNER)\n'
            'if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/fixture.cpp")\n'
            'add_library(fixture_module SHARED fixture.cpp)\n'
            'set(_pf_d8_equivalence_command)\n'
            'if(PINEFORGE_ENABLE_SANITIZERS)\n'
            'if(APPLE)\n'
            'set(_pf_d8_runtime_environment '
            '"DYLD_INSERT_LIBRARIES=${_pf_d8_sanitizer_runtime}")\n'
            'else()\n'
            'set(_pf_d8_runtime_environment "LD_PRELOAD=${_pf_d8_sanitizer_runtime}")\n'
            'endif()\n'
            'list(APPEND _pf_d8_equivalence_command ${CMAKE_COMMAND} -E env '
            '"${_pf_d8_runtime_environment}" '
            '"ASAN_OPTIONS=detect_leaks=0:halt_on_error=1:abort_on_error=1" '
            '"UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1")\n'
            'endif()\n'
            'list(APPEND _pf_d8_equivalence_command ${Python3_EXECUTABLE} -B '
            'fixture.py --library $<TARGET_FILE:fixture_module> '
            '--runner $<TARGET_FILE:pineforge-live> --require-terminal-receipts)\n'
            'add_test(NAME test_module_python COMMAND ${_pf_d8_equivalence_command})\n'
            'endif()\n'
            'endif()\n' + INCLUDE_LOOP)
        result = self.run_checker()
        self.assertEqual(0, result.returncode, result.stdout + result.stderr)


class TimeoutControls(CMakeControls):
    """H2-8: registered rows cannot declare a deadline, even zero."""

    ROW = ('add_test(NAME test_deadline COMMAND ${Python3_EXECUTABLE} '
           'fixture.py)\n')

    def check_inputs(self, statement: str, location: str) -> subprocess.CompletedProcess:
        if location == 'lane':
            self.lane.write_text(self.ROW + statement + '\n')
            self.cmake.write_text(INCLUDE_LOOP)
        elif location == 'fence':
            self.lane.write_text(self.ROW)
            self.cmake.write_text(
                INCLUDE_LOOP + '# --- lane property-control begin ---\n'
                + statement + '\n# --- lane property-control end ---\n')
        else:
            self.lane.write_text(REGISTRATION)
            self.cmake.write_text(self.ROW + statement + '\n' + INCLUDE_LOOP)
        return self.run_checker()

    def assert_deadline_refused(self, statement: str, location: str) -> None:
        result = self.check_inputs(
            'set_tests_properties(test_deadline PROPERTIES LABELS TIMEOUT RUN_SERIAL TRUE)',
            location)
        self.assertEqual(0, result.returncode, result.stdout + result.stderr)
        result = self.check_inputs(statement, location)
        self.assertEqual(1, result.returncode, result.stdout + result.stderr)
        self.assertIn('TIMEOUT is forbidden (this repository declares no time limits)', result.stderr)

    def test_lane_timeout_is_refused(self) -> None:
        for key in ('TIMEOUT', 'timeout', '"TIMEOUT"', '[=[TIMEOUT]=]'):
            for value in ('0', '30', '"${deadline}"'):
                with self.subTest(key=key, value=value):
                    self.assert_deadline_refused(
                        f'set_tests_properties(test_deadline PROPERTIES {key} {value})',
                        'lane')

    def test_fenced_timeout_is_refused_through_both_property_apis(self) -> None:
        for statement in (
                'set_tests_properties(test_deadline PROPERTIES TIMEOUT 3600)',
                'set_property(TEST test_deadline PROPERTY TIMEOUT 3600)',
                'set_property(TEST test_deadline APPEND PROPERTY "timeout" 0)'):
            with self.subTest(statement=statement):
                self.assert_deadline_refused(statement, 'fence')

    def test_new_main_file_row_timeout_is_refused(self) -> None:
        for statement in (
                'set_tests_properties(test_deadline PROPERTIES TIMEOUT 3600)',
                'set_property(TEST test_deadline PROPERTY TIMEOUT 1800)',
                'set_tests_properties(test_deadline PROPERTIES LABELS fast;TIMEOUT;30)'):
            with self.subTest(statement=statement):
                self.assert_deadline_refused(statement, 'main')

    def test_main_ownership_deadline_is_refused_even_without_new_rows(self) -> None:
        legacy = (
            'set_tests_properties(test_selected_window_ownership_manifest\n'
            '    ${_pf_ownership_control_shards} test_selected_window_ownership_d4\n'
            '    PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR} TIMEOUT 180)\n')
        self.lane.write_text(REGISTRATION)
        self.cmake.write_text(legacy.replace(' TIMEOUT 180', '') + INCLUDE_LOOP)
        result = self.run_checker()
        self.assertEqual(0, result.returncode, result.stdout + result.stderr)
        for statement in (
                legacy,
                legacy.replace('test_selected_window_ownership_d4',
                               'test_selected_window_ownership_d4 test_new_row')):
            with self.subTest(statement=statement):
                self.cmake.write_text(statement + INCLUDE_LOOP)
                result = self.run_checker()
                self.assertEqual(1, result.returncode, result.stdout + result.stderr)
                self.assertIn('TIMEOUT is forbidden (this repository declares no time limits)', result.stderr)


class FenceControls(CMakeControls):
    OWNER = 'core-cr150-owner'
    OTHER = 'core-cr150-other'

    def setUp(self) -> None:
        super().setUp()
        self.write_lane(self.OWNER, 'pineforge_add_unit_test(test_owner)\n')
        self.write_lane(
            self.OTHER,
            'pineforge_add_unit_test(test_other)\n'
            'add_test(NAME test_other_script COMMAND ${Python3_EXECUTABLE} other.py)\n')
        self.sources('test_owner', 'test_other')

    def sources(self, *names: str) -> None:
        for name in names:
            # These files satisfy the checker's source-presence lookup only;
            # the controls never configure CMake or compile fixture sources.
            (self.root / 'tests' / f'{name}.cpp').write_text(
                '// Source-presence fixture for the CMake checker.\n')

    def write_lane(self, lane: str, text: str) -> None:
        (self.lane.parent / f'{lane}.cmake').write_text(text)

    def fence(self, body: str, lane: str = OWNER) -> str:
        return (f'# --- lane {lane} begin ---\n'
                f'{body}'
                f'# --- lane {lane} end ---\n')

    def real_lane(self, name: str) -> None:
        self.write_lane({'l6b1': 'report-sink-format', 'l6b2': 'report-sink-equity', 'l6b3': 'report-sink-record-kinds', 'l9a': 'run-json-sink-full-output', 'l19b': 'group-receipt-retirement'}[name], (FIXTURES / f'lane-{name}.cmake').read_text())
        self.sources('test_report_sink_format', 'test_report_sink_l6b1',
                     'test_report_sink_equity', 'test_report_sink_l6b3',
                     'test_group_receipt_retirement', 'test_report_sink_selected_l17a')

    def real_tail(self, name: str) -> str:
        return (FIXTURES / f'tail-{name}.cmake').read_text()

    def assert_tail_passes(self, tail: str) -> None:
        self.cmake.write_text(INCLUDE_LOOP + tail)
        result = self.run_checker()
        self.assertEqual(0, result.returncode, result.stdout + result.stderr)
        self.assertIn('CMake lane directory is valid', result.stdout)

    def assert_tail_refused(self, tail: str, reason: str, *, before: str = '') -> None:
        # This positive half makes every new negative control fail on the
        # 5be8c54e7 checker, which rejects all nonempty fenced tails.
        self.assert_tail_passes(self.fence(
            'target_compile_definitions(test_owner PRIVATE OWNER=1)\n'))
        self.cmake.write_text(before + INCLUDE_LOOP + tail)
        result = self.run_checker()
        output = result.stdout + result.stderr
        self.assertEqual(1, result.returncode, output)
        self.assertIn(str(self.cmake), output)
        self.assertIn(reason, output)

    def test_keyword_rows_belong_to_their_lane_and_fence(self) -> None:
        self.sources('test_kw_alpha', 'test_kw_beta')
        self.write_lane(self.OWNER, '''pineforge_add_unit_test(test_kw_alpha
    DEFINITIONS KW_ALPHA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
                KW_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/kw_alpha/data"
    ROWS kw_alpha_one --one kw_alpha_two 2/2
    TWINS kw_alpha_three third)
set_tests_properties(test_kw_alpha kw_alpha_one kw_alpha_two kw_alpha_three PROPERTIES LABELS slow)
''')
        self.assert_tail_passes(self.fence('''pineforge_add_unit_test(test_kw_beta
    NO_DEFAULT_ROW DEFINITIONS KW_BETA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/kw_beta"
    TWINS kw_beta_one first kw_beta_two second
    ROWS kw_beta_three third)
set_tests_properties(kw_beta_one kw_beta_two kw_beta_three PROPERTIES LABELS slow)
target_compile_options(test_kw_beta PRIVATE -UNDEBUG)
'''))

    def test_keyword_unit_refusals_in_lanes_and_fences(self) -> None:
        self.sources('test_kw_alpha')
        for arguments, reason in (
                ('test_kw_alpha ROWS ${kw_row} first', 'ROWS row name'),
                ('test_kw_missing NO_DEFAULT_ROW', 'has no tests/test_kw_missing.cpp'),
                ('test_kw_alpha TWINS kw_twin ${kw_case}', 'TWINS argument must be one literal word'),
                ('test_kw_alpha ROWS kw_row "two words"', 'ROWS argument must be one literal word'),
                ('test_kw_alpha DEFINITIONS bad="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"', 'macro name'),
                ('test_kw_alpha DEFINITIONS KW_DIR="${CMAKE_CURRENT_SOURCE_DIR}/other"', 'tests/fixtures'),
                ('test_kw_alpha DEFINITIONS KW_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/../other"',
                 'tests/fixtures'),
                ('test_kw_alpha ROWS kw_row', 'ROWS needs pairs'),
                ('test_kw_alpha TWINS kw_twin first kw_extra', 'TWINS needs pairs'),
                ('test_kw_alpha NO_DEFAULT_ROW UNKNOWN', 'unknown word'),
                ('test_kw_alpha ROWS kw_one first ROWS kw_two second', 'ROWS given twice'),
                ('test_kw_alpha NO_DEFAULT_ROW NO_DEFAULT_ROW', 'NO_DEFAULT_ROW given twice'),
                ('test_kw_alpha DEFINITIONS TWINS kw_twin first', 'DEFINITIONS needs values'),
                ('test_kw_alpha TWINS', 'TWINS needs values')):
            call = f'pineforge_add_unit_test({arguments})\n'
            for fenced in (False, True):
                with self.subTest(arguments=arguments, fenced=fenced):
                    self.write_lane(self.OWNER, '' if fenced else call)
                    self.cmake.write_text(INCLUDE_LOOP + (self.fence(call) if fenced else ''))
                    result = self.run_checker()
                    self.assertEqual(1, result.returncode, result.stdout + result.stderr)
                    self.assertIn(reason, result.stderr)

    def test_fixture_and_path_rows_are_owned_with_or_without_data(self) -> None:
        self.sources('test_kw_fixture', 'test_kw_args', 'test_kw_header')
        for call, names in (
                ('test_kw_fixture FIXTURE fixtures/kw+data/rows.tsv ROWS kw_fixture_one first',
                 'test_kw_fixture kw_fixture_one'),
                ('test_kw_args ARGS kw_arg_one fixtures/one.tsv kw_arg_two fixtures/sub/two.tsv',
                 'test_kw_args kw_arg_one kw_arg_two'),
                ('test_kw_header FIXTURE made_up_data.hpp NO_DEFAULT_ROW ARGS kw_arg_file fixtures/x.tsv',
                 'kw_arg_file')):
            with self.subTest(call=call):
                self.write_lane(self.OWNER, f'pineforge_add_unit_test({call})\n'
                                f'set_tests_properties({names} PROPERTIES LABELS slow)\n')
                self.assert_tail_passes('')

    def test_fixture_and_args_path_refusals(self) -> None:
        self.sources('test_kw_fixture')
        for arguments, reason in (
                ('FIXTURE fixtures/${kw_file}', 'FIXTURE path'),
                ('ARGS kw_arg_one fixtures/${kw_file}', 'ARGS path'),
                ('FIXTURE src/x.tsv', 'FIXTURE path'),
                ('ARGS kw_arg_one src/x.tsv', 'ARGS path'),
                ('FIXTURE fixtures/../x.tsv', 'FIXTURE path'),
                ('ARGS kw_arg_one /abs/x.tsv', 'ARGS path'),
                ('FIXTURE fixtures//x.tsv', 'FIXTURE path'),
                ('FIXTURE fixtures/x/', 'FIXTURE path'),
                ('FIXTURE "fixtures/x.tsv"', 'FIXTURE path'),
                ('FIXTURE sub/made_up_data.hpp', 'FIXTURE path'),
                ('FIXTURE ../made_up_data.hpp', 'FIXTURE path'),
                ('FIXTURE fixtures/made_up_data.hpp', 'FIXTURE path'),
                ('ARGS kw_arg_one made_up_data.hpp', 'ARGS path'),
                ('ARGS kw_arg_one fixtures/made_up_data.hpp', 'ARGS path'),
                ('ARGS ${kw_row} fixtures/x.tsv', 'ARGS row name'),
                ('ARGS kw_arg_one fixtures/x.tsv kw_arg_two', 'ARGS needs pairs'),
                ('FIXTURE fixtures/x.tsv FIXTURE made_up_data.hpp', 'FIXTURE given twice'),
                ('FIXTURE fixtures/x.tsv fixtures/y.tsv', 'FIXTURE needs one path'),
                ('FIXTURE', 'FIXTURE needs one path')):
            with self.subTest(arguments=arguments):
                self.write_lane(self.OWNER, f'pineforge_add_unit_test(test_kw_fixture {arguments})\n')
                result = self.run_checker()
                self.assertEqual(1, result.returncode, result.stdout + result.stderr)
                self.assertIn(reason, result.stderr)

    def test_keyword_unit_without_default_owns_only_explicit_rows(self) -> None:
        self.sources('test_kw_alpha')
        self.write_lane(self.OWNER, 'pineforge_add_unit_test(test_kw_alpha NO_DEFAULT_ROW '
                        'ROWS kw_alpha_one first)\n'
                        'set_tests_properties(test_kw_alpha PROPERTIES LABELS slow)\n')
        result = self.run_checker()
        self.assertEqual(1, result.returncode, result.stdout + result.stderr)
        self.assertIn("test 'test_kw_alpha' is not owned", result.stderr)

    def test_keyword_twin_cannot_be_registered_in_a_second_lane(self) -> None:
        self.sources('test_kw_alpha', 'test_kw_beta')
        self.write_lane(self.OWNER, 'pineforge_add_unit_test(test_kw_alpha TWINS kw_shared first)\n')
        self.write_lane(self.OTHER, 'pineforge_add_unit_test(test_kw_beta ROWS kw_shared second)\n')
        result = self.run_checker()
        self.assertEqual(1, result.returncode, result.stdout + result.stderr)
        self.assertIn("test 'kw_shared' is created by", result.stderr)

    def test_real_cmake_has_no_retired_fence_markers(self) -> None:
        real_cmake = ROOT / 'tests' / 'CMakeLists.txt'
        lane_files = sorted(
            path for path in check_lanes_cmake_d.LANE_DIR.glob('*.cmake')
            if path.is_file())
        declared_inputs([real_cmake, *lane_files])
        lane_names = {path.stem for path in lane_files}
        marker_count = 0
        for line_number, line in enumerate(
                real_cmake.read_text(encoding='utf-8').splitlines(), 1):
            marker = line.strip()
            if not (marker.startswith('# --- ') and marker.endswith(' ---')):
                continue
            marker_count += 1
            with self.subTest(line=line_number):
                words = marker[len('# --- '):-len(' ---')].split()
                self.assertEqual(3, len(words),
                                 'fence marker must contain three words')
                self.assertEqual('lane', words[0],
                                 'fence marker must start with lane')
                self.assertIn(words[1], lane_names,
                              'fence marker must name a current lane')
                self.assertIn(words[2], ('begin', 'end'),
                              'fence marker must end with begin or end')
        self.assertGreater(marker_count, 0, 'no lane fence markers found')

    def test_fence_before_include_loop_is_refused(self) -> None:
        self.assert_tail_refused(
            '', 'fence must follow the lane include block',
            before=self.fence('target_compile_definitions(test_owner PRIVATE OWNER=1)\n'))

    def test_unfenced_statement_after_loop_is_refused(self) -> None:
        self.assert_tail_refused(
            'target_compile_definitions(test_owner PRIVATE OWNER=1)\n',
            'unfenced statement after the lane include block')

    def test_begin_without_end_is_refused(self) -> None:
        self.assert_tail_refused(
            f'# --- lane {self.OWNER} begin ---\n'
            'target_compile_definitions(test_owner PRIVATE OWNER=1)\n',
            'missing end fence')

    def test_mismatched_fence_names_are_refused(self) -> None:
        self.assert_tail_refused(
            f'# --- lane {self.OWNER} begin ---\n'
            f'# --- lane {self.OTHER} end ---\n',
            'does not match begin fence')

    def test_fence_without_lane_file_is_refused(self) -> None:
        # The supplied L17a tail also includes L6b1, which does have a lane
        # file. Do not install the empty lane-l17a input as an ownership grant.
        self.real_lane('l6b1')
        self.assert_tail_refused(self.real_tail('l17a'),
                                 'fence has no lane file tests/lanes.d/selected-capture-window-values.cmake')

    def test_foreign_target_writes_are_refused(self) -> None:
        statements = (
            'target_compile_definitions(test_other PRIVATE STOLEN=1)',
            'target_compile_options("test_other" PRIVATE -UNDEBUG)',
            'target_link_libraries([=[test_other]=] PRIVATE pineforge)',
            'target_link_options(test_other PRIVATE -rdynamic)',
            'target_include_directories(test_other PRIVATE include)',
            'target_sources(test_other PRIVATE helper.cpp)',
            'set_target_properties(test_owner test_other PROPERTIES PREFIX "")',
            'add_library(test_othertest_owner MODULE helper.cpp)\n'
            'set_target_properties(test_other#[=[separator]=]test_owner PROPERTIES PREFIX "")',
            'add_dependencies(test_other test_owner)',
        )
        for statement in statements:
            with self.subTest(statement=statement):
                self.assert_tail_refused(self.fence(statement + '\n'),
                                         "target 'test_other' is not owned by")

    def test_add_compile_options_is_refused(self) -> None:
        self.assert_tail_refused(self.fence('add_compile_options(-UNDEBUG)\n'),
                                 'statement add_compile_options() is not allowed in a fence')

    def test_include_directories_is_refused(self) -> None:
        self.assert_tail_refused(self.fence('include_directories(include)\n'),
                                 'statement include_directories() is not allowed in a fence')

    def test_link_libraries_is_refused(self) -> None:
        self.assert_tail_refused(self.fence('link_libraries(pineforge)\n'),
                                 'statement link_libraries() is not allowed in a fence')

    def test_set_cmake_variable_is_refused(self) -> None:
        self.assert_tail_refused(self.fence('set(CMAKE_CXX_FLAGS "-UNDEBUG")\n'),
                                 'statement set() is not allowed in a fence')

    def test_other_directory_and_unknown_commands_are_refused(self) -> None:
        statements = (
            ('add_compile_definitions', 'ESCAPE=1'),
            ('add_definitions', '-DESCAPE=1'),
            ('add_link_options', '-rdynamic'),
            ('link_directories', 'lib'),
            ('set_directory_properties', 'PROPERTIES COMPILE_OPTIONS -UNDEBUG'),
            ('include', 'escape.cmake'),
            ('file', 'WRITE escape.cmake data'),
            ('execute_process', 'COMMAND true'),
            ('add_subdirectory', 'other'),
            ('cmake_language', 'EVAL CODE "message(escape)"'),
        )
        for name, arguments in statements:
            with self.subTest(name=name):
                self.assert_tail_refused(
                    self.fence(f'{name}({arguments})\n'),
                    f'statement {name}() is not allowed in a fence')

    def test_duplicate_fence_is_refused(self) -> None:
        self.assert_tail_refused(self.fence('') + self.fence(''),
                                 'duplicate lane fence')

    def test_nested_fences_are_refused(self) -> None:
        self.assert_tail_refused(self.fence(self.fence('', self.OTHER)),
                                 'nested lane fence')

    def test_set_property_global_is_refused(self) -> None:
        self.assert_tail_refused(
            self.fence('set_property(GLOBAL PROPERTY JOB_POOLS escape=1)\n'),
            'only set_property(TEST ...) is allowed in a fence')

    def test_set_property_directory_is_refused(self) -> None:
        self.assert_tail_refused(
            self.fence('set_property(DIRECTORY PROPERTY COMPILE_OPTIONS -UNDEBUG)\n'),
            'only set_property(TEST ...) is allowed in a fence')

    def test_set_property_skip_return_code_must_be_77(self) -> None:
        registration = (
            'add_test(NAME test_fence_skip COMMAND ${Python3_EXECUTABLE} fixture.py)\n')
        for key in ('SKIP_RETURN_CODE', 'skip_return_code'):
            with self.subTest(key=key):
                self.assert_tail_passes(self.fence(
                    registration + f'set_property(TEST test_fence_skip PROPERTY {key} 77)\n'))
                for value in ('0', '1', '-1', '"${skip_code}"', '', '77 1', '"77;1"'):
                    with self.subTest(value=value):
                        self.assert_tail_refused(self.fence(
                            registration
                            + f'set_property(TEST test_fence_skip PROPERTY {key} {value})\n'),
                            'SKIP_RETURN_CODE must be 77')

    def test_add_test_cannot_claim_another_lanes_test(self) -> None:
        self.assert_tail_refused(self.fence(
            'add_test(NAME test_other_script COMMAND ${Python3_EXECUTABLE} stolen.py)\n'
            'set_property(TEST test_other_script APPEND PROPERTY ENVIRONMENT "STOLEN=1")\n'),
            "test 'test_other_script' is created by")

    def test_add_library_cannot_claim_another_lanes_target(self) -> None:
        self.assert_tail_refused(self.fence(
            'add_library(test_other MODULE stolen.cpp)\n'),
            "target 'test_other' is created by")

    def test_foreign_test_properties_are_refused(self) -> None:
        for statement in (
                'set_property(TEST test_other_script APPEND PROPERTY ENVIRONMENT "STOLEN=1")',
                'set_property(TEST test_owner;test_other PROPERTY TIMEOUT 30)',
                'set_tests_properties(test_owner test_other PROPERTIES TIMEOUT 30)'):
            with self.subTest(statement=statement):
                self.assert_tail_refused(self.fence(statement + '\n'), 'is not owned by')

    def test_fence_cannot_claim_a_target_from_the_main_file(self) -> None:
        self.assert_tail_refused(
            self.fence('add_library(existing_module MODULE stolen.cpp)\n'),
            "target 'existing_module' is created by",
            before='add_library(existing_module MODULE existing.cpp)\n')

    def test_short_fence_name_is_not_a_lane_file_stem(self) -> None:
        self.real_lane('l6b2')
        self.assert_tail_refused(self.fence('', 'l6b2'), 'l6b2.cmake')

    def test_unfenced_statement_between_or_after_fences_is_refused(self) -> None:
        write = 'target_compile_definitions(test_owner PRIVATE OWNER=1)\n'
        for tail in (self.fence('') + write + self.fence('', self.OTHER),
                     self.fence('') + write):
            with self.subTest(tail=tail):
                self.assert_tail_refused(
                    tail, 'unfenced statement after the lane include block')

    def test_canonical_fast_registration_after_final_fence_is_accepted(self) -> None:
        registration = ci_preflight.FAST_TEST_REGISTRATION
        for suffix in (
                registration,
                '# The fast-row registration stays last.\n' + registration +
                '# Only a trailing comment.\n',
                registration.replace('    ', '\t')):
            with self.subTest(suffix=suffix):
                self.assert_tail_passes(self.fence('') + suffix)

    def test_statement_after_fast_registration_is_refused(self) -> None:
        tail = self.fence('') + ci_preflight.FAST_TEST_REGISTRATION
        self.assert_tail_passes(tail)
        self.assert_tail_refused(
            tail + 'set_tests_properties(test_ta PROPERTIES LABELS "cr999")\n',
            'unfenced statement after the lane include block')

    def test_statement_before_fast_registration_is_refused(self) -> None:
        self.assert_tail_passes(self.fence('') + ci_preflight.FAST_TEST_REGISTRATION)
        self.assert_tail_refused(
            self.fence('') +
            'set_tests_properties(test_ta PROPERTIES SKIP_RETURN_CODE 77)\n' +
            ci_preflight.FAST_TEST_REGISTRATION,
            'unfenced statement after the lane include block')

    def test_changed_fast_registration_is_refused(self) -> None:
        registration = ci_preflight.FAST_TEST_REGISTRATION
        self.assert_tail_passes(self.fence('') + registration)
        changed = registration.replace('LABELS fast)', 'LABELS tast)', 1)
        self.assertNotEqual(registration, changed)
        self.assert_tail_refused(
            self.fence('') + changed,
            'unfenced statement after the lane include block')

    def test_fast_registration_constant_matches_preflight(self) -> None:
        self.assertEqual(ci_preflight.FAST_TEST_REGISTRATION,
                         check_lanes_cmake_d.FAST_TEST_REGISTRATION)

    def test_variable_and_generator_expression_write_names_are_refused(self) -> None:
        for target in ('${destination}', '"${destination}"', '$<TARGET_FILE:test_other>',
                       'test_owner;test_other'):
            with self.subTest(target=target):
                self.assert_tail_refused(
                    self.fence(f'target_compile_definitions({target} PRIVATE ESCAPE=1)\n'),
                    'literal target and a scope')

    def test_adjacent_quoted_write_names_are_refused(self) -> None:
        self.assert_tail_refused(self.fence(
            'set_target_properties("test_other""test_owner" PROPERTIES PREFIX "")\n'),
            'fence arguments need whitespace separation')

    def test_bracketed_test_name_keeps_its_creator(self) -> None:
        self.write_lane(
            self.OTHER,
            'add_test(NAME [=[\ntest_other_script]=] COMMAND ${Python3_EXECUTABLE} other.py)\n')
        self.assert_tail_refused(self.fence(
            'add_test(NAME test_other_script COMMAND ${Python3_EXECUTABLE} stolen.py)\n'),
            "test 'test_other_script' is created by")

    def test_other_target_generator_expressions_are_refused(self) -> None:
        for expression in ('$<TARGET_PROPERTY:test_other,TYPE>',
                           '$<TARGET_LINKER_FILE:test_other>',
                           '$<${target_reader}:${target_name}>',
                           '$<TARGET_FILE:$<IF:$<BOOL:1>,test_other,test_owner>>'):
            with self.subTest(expression=expression):
                self.assert_tail_refused(self.fence(
                    f'target_compile_definitions(test_owner PRIVATE "READ={expression}")\n'),
                    'only literal $<TARGET_FILE:...> reads are allowed')

    def test_bare_other_lane_target_read_is_refused(self) -> None:
        self.assert_tail_refused(self.fence(
            'target_link_libraries(test_owner PRIVATE test_other)\n'),
            'external target reads require $<TARGET_FILE:...> or if(TARGET ...)')

    def test_alias_and_imported_targets_are_refused(self) -> None:
        for creation in ('add_library(alias ALIAS test_other)',
                         'add_library(imported MODULE IMPORTED)',
                         'add_executable(alias ALIAS test_other)'):
            with self.subTest(creation=creation):
                self.assert_tail_refused(self.fence(creation + '\n'),
                                         'ALIAS and IMPORTED targets are not allowed')

    def test_dynamic_creation_options_cannot_hide_an_alias(self) -> None:
        for creation in ('add_library(own_alias ${creation_kind} test_other)',
                         'add_library(own_module MODULE ${creation_kind})',
                         'add_executable(own_alias ${creation_kind} test_other)'):
            with self.subTest(creation=creation):
                self.assert_tail_refused(self.fence(creation + '\n'),
                                         'target creation options must be literal')

    def test_lane_file_properties_stay_restricted_with_a_fence(self) -> None:
        tail = self.fence('target_compile_definitions(test_owner PRIVATE OWNER=1)\n')
        self.assert_tail_passes(tail)
        self.lane.write_text(
            REGISTRATION +
            'set_tests_properties(test_lane_property PROPERTIES ENVIRONMENT "ESCAPE=1")\n')
        self.cmake.write_text(INCLUDE_LOOP + tail)
        result = self.run_checker()
        self.assertEqual(1, result.returncode, result.stdout + result.stderr)
        self.assertIn('property ENVIRONMENT is explicitly forbidden in a lane file', result.stderr)

    def test_conditional_blocks_must_balance_inside_each_fence(self) -> None:
        cases = (
            ('else()\n', 'else() without if()'),
            ('elseif(UNIX)\n', 'elseif() without if()'),
            ('endif()\n', 'endif() without if()'),
            ('if(UNIX)\n', 'missing endif()'),
            ('if(UNIX)\nelse()\nelseif(APPLE)\nendif()\n', 'elseif() after else()'),
        )
        for body, reason in cases:
            with self.subTest(body=body):
                self.assert_tail_refused(self.fence(body), reason)

    def test_include_loop_contract_is_preserved(self) -> None:
        self.assert_tail_passes(self.fence(
            'target_compile_definitions(test_owner PRIVATE OWNER=1)\n'))
        for original, replacement, reason in (
                ('CONFIGURE_DEPENDS ', '', 'does not use CONFIGURE_DEPENDS'),
                ('list(SORT LANE_CMAKE)', 'list(REVERSE LANE_CMAKE)', 'is not sorted'),
                ('IN LISTS LANE_CMAKE', 'IN ITEMS other.cmake', 'does not use LANE_CMAKE'),
                ('include("${lane_file}")', 'include("other.cmake")', 'does not include each lane file')):
            with self.subTest(replacement=replacement):
                self.cmake.write_text(INCLUDE_LOOP.replace(original, replacement) + self.fence(
                    'target_compile_definitions(test_owner PRIVATE OWNER=1)\n'))
                result = self.run_checker()
                self.assertEqual(1, result.returncode, result.stdout + result.stderr)
                self.assertIn(reason, result.stderr)

    def test_real_l6b1_block_passes(self) -> None:
        self.real_lane('l6b1')
        self.assert_tail_passes(self.real_tail('l6b1'))

    def test_real_l6b2_block_passes(self) -> None:
        self.real_lane('l6b2')
        self.assert_tail_passes(self.real_tail('l6b2'))

    def test_real_l6b3_block_passes(self) -> None:
        self.real_lane('l6b3')
        self.assert_tail_passes(self.real_tail('l6b3'))

    def test_real_l9a_block_passes(self) -> None:
        self.real_lane('l9a')
        self.real_lane('l6b1')
        self.assert_tail_passes(self.real_tail('l9a'))

    def test_real_l19b_block_passes(self) -> None:
        self.real_lane('l19b')
        self.assert_tail_passes(self.real_tail('l19b'))

    def test_real_blocks_pass_together(self) -> None:
        names = ('l6b1', 'l6b2', 'l6b3', 'l9a', 'l19b')
        for name in names:
            self.real_lane(name)
        self.assert_tail_passes(''.join(self.real_tail(name) for name in names))

    def test_own_target_and_test_statements_pass(self) -> None:
        self.assert_tail_passes(self.fence('''
add_library(own_module MODULE helper.cpp)
add_executable(own_host helper.cpp)
target_compile_definitions("test_owner" PRIVATE OWN=1)
target_compile_options([=[test_owner]=] PRIVATE -UNDEBUG)
target_link_libraries(test_owner PRIVATE own_module)
target_link_options(test_owner PRIVATE "-Wl,-rpath,$<TARGET_FILE:own_module>")
target_include_directories(test_owner PRIVATE "${PROJECT_SOURCE_DIR}/include")
target_sources(test_owner PRIVATE helper.cpp)
set_target_properties(test_owner own_module PROPERTIES PREFIX "")
add_dependencies(test_owner own_module own_host)
add_test(NAME own_script COMMAND ${Python3_EXECUTABLE} own.py)
set_property(TEST own_script test_owner APPEND PROPERTY ENVIRONMENT "OWN=1")
set_tests_properties(own_script test_owner PROPERTIES RUN_SERIAL TRUE)
if(TARGET test_other)
    target_compile_definitions(test_owner PRIVATE "OTHER=$<TARGET_FILE:test_other>")
    target_compile_definitions(test_owner PRIVATE
        "OTHER_IF_DEBUG=$<$<CONFIG:Debug>:$<TARGET_FILE:test_other>>")
elseif(APPLE)
    target_compile_definitions(test_owner PRIVATE APPLE=1)
else()
    target_compile_definitions(test_owner PRIVATE FALLBACK=1)
endif()
'''))

    def test_ownership_in_other_fence_cannot_be_claimed(self) -> None:
        creation = self.fence('add_library(foreign_module MODULE helper.cpp)\n', self.OTHER)
        write = self.fence('target_compile_definitions(foreign_module PRIVATE STOLEN=1)\n')
        for tail in (creation + write, write + creation):
            with self.subTest(tail=tail):
                self.assert_tail_refused(tail, "target 'foreign_module' is not owned by")

    def test_fence_markers_in_literal_arguments_are_not_boundaries(self) -> None:
        for opening, closing in (('[=[', ']=]'), ('"', '"')):
            with self.subTest(opening=opening):
                self.assert_tail_passes(self.fence(
                    'set_property(TEST test_owner PROPERTY ENVIRONMENT ' + opening + '''
# --- lane absent begin ---
add_compile_options(literal text)
# --- lane absent end ---
''' + closing + ')\n'))

    def test_fence_markers_in_bracket_comments_are_not_boundaries(self) -> None:
        self.assert_tail_passes(self.fence('''#[=[
# --- lane absent begin ---
add_compile_options(comment text)
# --- lane absent end ---
]=]
target_compile_definitions(test_owner PRIVATE OWNER=1)
'''))


if __name__ == '__main__':
    unittest.main(verbosity=2)
