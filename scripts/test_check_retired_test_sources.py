#!/usr/bin/env python3
"""Tests for scripts/check_retired_test_sources.py over private temporary git repos."""
from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent.parent
SCRIPT = ROOT / 'scripts/check_retired_test_sources.py'
PREFIX = 'retired test sources: '

SAMPLE_CMAKE = """set(TEST_SOURCES
    test_alpha
    test_alpha_l4c
    test_kept
    test_orphan
    test_seam
    test_live_only
)

set(L3A_LEGACY_OWNER_TEST_SOURCES
    test_alpha
    test_kept
    test_orphan
)

list(REMOVE_ITEM L3A_LEGACY_OWNER_TEST_SOURCES
    test_kept
)
list(REMOVE_ITEM TEST_SOURCES ${L3A_LEGACY_OWNER_TEST_SOURCES})

list(REMOVE_ITEM TEST_SOURCES
    test_seam
)

foreach(test_name ${TEST_SOURCES})
    pineforge_add_unit_test(${test_name})
endforeach()
"""

REGISTRATION_INCLUDE = """file(GLOB TEST_REGISTRATIONS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/lanes.d/*.cmake")
list(SORT TEST_REGISTRATIONS)
foreach(registration IN LISTS TEST_REGISTRATIONS)
    include("${registration}")
endforeach()
"""

BASE_CPP = (
    'int main() {\n'
    '    int baseline = 1;\n'
    '    return baseline - 1;\n'
    '}\n'
)

ADDED_ROW = '    int added_row = 2;\n'


class RetiredTestSourcesTests(unittest.TestCase):
    """Behavior and range controls for the retired test-source guard."""

    @staticmethod
    def git(repo: Path, *args: str) -> str:
        env = {key: value for key, value in os.environ.items()
               if not key.startswith('GIT_')}
        result = subprocess.run(
            ['git', '-C', str(repo), '-c', 'user.name=Test',
             '-c', 'user.email=test@example.invalid', '-c', 'commit.gpgSign=false',
             '-c', f'core.hooksPath={os.devnull}', '-c', 'advice.detachedHead=false', *args],
            capture_output=True, text=True, env=env)
        if result.returncode:
            raise AssertionError(f'git {" ".join(args)} failed: {result.stderr}')
        return result.stdout.strip()

    def make_repo(self, cmake_text: str = SAMPLE_CMAKE,
                  files: dict[str, str] | None = None) -> tuple[Path, str]:
        area = Path(tempfile.mkdtemp(prefix='pineforge-retired-tests-'))
        self.addCleanup(shutil.rmtree, area, True)
        repo = area / 'repo'
        repo.mkdir()
        seed_files = {
            'tests/CMakeLists.txt': cmake_text,
            'tests/test_alpha.cpp': BASE_CPP,
            'tests/test_alpha_l4c.cpp': BASE_CPP,
            'tests/test_kept.cpp': BASE_CPP,
            'tests/test_orphan.cpp': BASE_CPP,
            'tests/test_seam.cpp': BASE_CPP,
            'tests/test_live_only.cpp': BASE_CPP,
            'README.md': 'Seed checkout.\n',
        }
        if files is not None:
            for rel, body in files.items():
                seed_files[rel] = body
        for rel, body in seed_files.items():
            target = repo / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(body, encoding='utf-8')
        self.git(repo, 'init', '-q', '--initial-branch=main')
        self.git(repo, 'add', '-A')
        self.git(repo, 'commit', '-q', '-m', 'Seed test tree')
        return repo, self.git(repo, 'rev-parse', 'HEAD')

    def commit_all(self, repo: Path, message: str = 'Change test source') -> str:
        self.git(repo, 'add', '-A')
        self.git(repo, 'commit', '-q', '-m', message)
        return self.git(repo, 'rev-parse', 'HEAD')

    def pr_env(self, repo: Path, base: str, head: str,
               event_name: str = 'pull_request') -> dict[str, str]:
        event_path = repo.parent / 'event.json'
        payload = {'pull_request': {'base': {'sha': base}, 'head': {'sha': head}}}
        event_path.write_text(json.dumps(payload), encoding='utf-8')
        return {'GITHUB_EVENT_NAME': event_name, 'GITHUB_EVENT_PATH': str(event_path)}

    def run_guard(self, repo: Path, extra_env: dict[str, str] | None = None,
                  *extra_args: str) -> subprocess.CompletedProcess[str]:
        env = {key: value for key, value in os.environ.items()
               if not key.startswith('GIT_')
               and key not in ('GITHUB_EVENT_NAME', 'GITHUB_EVENT_PATH',
                               'PINEFORGE_DOC_REVERT_BASE')}
        if extra_env:
            for key, value in extra_env.items():
                env[key] = value
        return subprocess.run(
            [sys.executable, '-B', str(SCRIPT), '--root', str(repo), *extra_args],
            cwd=repo, capture_output=True, text=True, env=env)

    @staticmethod
    def append_row(path: Path, row: str = ADDED_ROW) -> None:
        lines = path.read_text(encoding='utf-8').splitlines(keepends=True)
        lines = [*lines[:-1], row, lines[-1]]
        path.write_text(''.join(lines), encoding='utf-8')

    def test_r1_refuses_line_added_to_retired_file_with_live_twin(self) -> None:
        repo, base = self.make_repo()
        self.append_row(repo / 'tests/test_alpha.cpp')
        head = self.commit_all(repo, 'Add row to retired test_alpha')
        result = self.run_guard(repo, self.pr_env(repo, base, head))
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn(f'{PREFIX}FAIL tests/test_alpha.cpp:', result.stdout)
        self.assertIn('tests/test_alpha_l4c.cpp', result.stdout)
        self.assertNotIn(f'{PREFIX}OK', result.stdout)

    def test_r1_refuses_line_added_to_retired_file_with_no_live_twin(self) -> None:
        for rel in ('tests/test_orphan.cpp', 'tests/test_seam.cpp'):
            with self.subTest(path=rel):
                repo, base = self.make_repo()
                self.append_row(repo / rel)
                head = self.commit_all(repo, f'Add row to retired {rel}')
                result = self.run_guard(repo, self.pr_env(repo, base, head))
                self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                self.assertIn(f'{PREFIX}FAIL {rel}:', result.stdout)
                self.assertIn('no live twin', result.stdout)
                self.assertNotIn(f'{PREFIX}OK', result.stdout)

    def test_g1_accepts_same_row_added_to_live_twin(self) -> None:
        repo, base = self.make_repo()
        self.append_row(repo / 'tests/test_alpha_l4c.cpp')
        head = self.commit_all(repo, 'Add row to live twin test_alpha_l4c')
        result = self.run_guard(repo, self.pr_env(repo, base, head))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn(f'{PREFIX}OK', result.stdout.splitlines())
        self.assertNotIn('FAIL', result.stdout)

    def test_g2_accepts_change_touching_no_retired_file(self) -> None:
        repo, base = self.make_repo()
        readme = repo / 'README.md'
        readme.write_text(readme.read_text(encoding='utf-8') + 'Unrelated note.\n',
                          encoding='utf-8')
        self.append_row(repo / 'tests/test_live_only.cpp')
        head = self.commit_all(repo, 'Edit non-retired files only')
        result = self.run_guard(repo, self.pr_env(repo, base, head))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn(f'{PREFIX}OK', result.stdout.splitlines())

    def test_g3_accepts_change_that_only_cuts_lines_from_retired_file(self) -> None:
        with self.subTest(kind='cut-line'):
            repo, base = self.make_repo()
            target = repo / 'tests/test_alpha.cpp'
            kept = [line for line in target.read_text(encoding='utf-8').splitlines(keepends=True)
                    if 'baseline = 1' not in line]
            target.write_text(''.join(kept), encoding='utf-8')
            head = self.commit_all(repo, 'Cut line from retired file')
            result = self.run_guard(repo, self.pr_env(repo, base, head))
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn(f'{PREFIX}OK', result.stdout.splitlines())
        with self.subTest(kind='cut-file'):
            repo, base = self.make_repo()
            self.git(repo, 'rm', '-q', 'tests/test_alpha.cpp')
            head = self.commit_all(repo, 'Cut retired file completely')
            result = self.run_guard(repo, self.pr_env(repo, base, head))
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn(f'{PREFIX}OK', result.stdout.splitlines())

    def test_g4_kept_list_readds_file_so_it_is_not_retired(self) -> None:
        repo, base = self.make_repo()
        self.append_row(repo / 'tests/test_kept.cpp')
        head = self.commit_all(repo, 'Add row to kept behavioral test')
        result = self.run_guard(repo, self.pr_env(repo, base, head))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn(f'{PREFIX}OK', result.stdout.splitlines())

    def test_g5_accepts_test_restored_by_committed_fragment(self) -> None:
        name_file = 'tests/lanes.d/names.cmake'
        base_names = 'set(restored_test test_orphan)\n'
        cmake = (SAMPLE_CMAKE + 'set(candidate_test test_alpha)\n'
                 + REGISTRATION_INCLUDE + 'set(candidate_test test_orphan)\n')
        repo, base = self.make_repo(cmake, {
            name_file: base_names,
            'tests/lanes.d/registration.cmake': (
                'list(APPEND TEST_SOURCES ${restored_test})\n'
                'pineforge_add_unit_test(${restored_test})\n'
            ),
        })
        (repo / name_file).write_text('set(restored_test ${candidate_test})\n', encoding='utf-8')
        self.append_row(repo / 'tests/test_alpha.cpp')
        head = self.commit_all(repo, 'Restore test_alpha and add a row')
        (repo / name_file).write_text(base_names, encoding='utf-8')
        result = self.run_guard(repo, self.pr_env(repo, base, head))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn(f'{PREFIX}OK', result.stdout.splitlines())
        self.assertNotIn('FAIL', result.stdout)

    def test_g6_counts_and_accepts_test_registered_only_in_fragment(self) -> None:
        repo, base = self.make_repo(SAMPLE_CMAKE + REGISTRATION_INCLUDE, {
            'tests/lanes.d/registration.cmake': 'pineforge_add_unit_test(test_fragment_only)\n',
            'tests/test_fragment_only.cpp': BASE_CPP,
        })
        self.append_row(repo / 'tests/test_fragment_only.cpp')
        head = self.commit_all(repo, 'Add row to test_fragment_only')
        result = self.run_guard(repo, self.pr_env(repo, base, head))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn(f'{PREFIX}OK', result.stdout.splitlines())
        self.assertNotIn('FAIL', result.stdout)
        self.assertIn(f'{PREFIX}cmake=tests/CMakeLists.txt retired=3 registered=4',
                      result.stdout.splitlines())

    def test_r3_inactive_fragment_text_does_not_restore_test(self) -> None:
        for label, text in (
            ('comment', '# list(APPEND TEST_SOURCES test_alpha)\n'
                        '# pineforge_add_unit_test(test_alpha)\n'),
            ('disabled', 'if(FALSE)\n'
                         '    list(APPEND TEST_SOURCES test_alpha)\n'
                         '    pineforge_add_unit_test(test_alpha)\n'
                         'endif()\n'),
        ):
            with self.subTest(kind=label):
                repo, base = self.make_repo(SAMPLE_CMAKE + REGISTRATION_INCLUDE, {
                    'tests/lanes.d/registration.cmake': text,
                })
                self.append_row(repo / 'tests/test_alpha.cpp')
                head = self.commit_all(repo, 'Add row to retired test_alpha')
                result = self.run_guard(repo, self.pr_env(repo, base, head))
                self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                self.assertIn(f'{PREFIX}FAIL tests/test_alpha.cpp:', result.stdout)
                self.assertNotIn(f'{PREFIX}OK', result.stdout)

    def test_r4_unusable_fragment_prevents_comparison(self) -> None:
        for label, body, reason in (
            ('malformed', b'list(APPEND TEST_SOURCES test_fragment_only\n', 'unclosed "("'),
            ('non-utf8', b'\xff\n', 'not valid UTF-8'),
        ):
            with self.subTest(kind=label):
                fragment = 'tests/lanes.d/registration.cmake'
                repo, base = self.make_repo(SAMPLE_CMAKE + REGISTRATION_INCLUDE, {
                    fragment: '# No additional tests.\n',
                })
                (repo / fragment).write_bytes(body)
                self.append_row(repo / 'tests/test_live_only.cpp')
                head = self.commit_all(repo, 'Change registration file and live test source')
                result = self.run_guard(repo, self.pr_env(repo, base, head))
                self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
                self.assertIn(f'{PREFIX}NOT COMPARED: {fragment}', result.stderr)
                self.assertIn(reason, result.stderr)
                self.assertNotIn(f'{PREFIX}OK', result.stdout)

    def test_r2_refuses_unestablishable_range(self) -> None:
        with self.subTest(case='no-event-no-base-no-main'):
            repo, _ = self.make_repo()
            self.append_row(repo / 'tests/test_alpha.cpp')
            self.commit_all(repo, 'Commit without main ref or event')
            self.git(repo, 'checkout', '-q', '--detach')
            self.git(repo, 'branch', '-q', '-D', 'main')
            result = self.run_guard(repo, {})
            self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
            self.assertIn(f'{PREFIX}NOT COMPARED:', result.stderr)
            self.assertIn('the range cannot be established', result.stderr)

        with self.subTest(case='unreadable-event-payload'):
            repo, _ = self.make_repo()
            self.append_row(repo / 'tests/test_alpha.cpp')
            self.commit_all(repo, 'Commit with unreadable event path')
            result = self.run_guard(repo, {
                'GITHUB_EVENT_NAME': 'pull_request_target',
                'GITHUB_EVENT_PATH': str(repo.parent / 'missing-event.json'),
            })
            self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
            self.assertIn(f'{PREFIX}NOT COMPARED:', result.stderr)
            self.assertIn('event payload cannot be read', result.stderr)

        with self.subTest(case='empty-bound-range'):
            repo, base = self.make_repo()
            result = self.run_guard(repo, self.pr_env(repo, base, base))
            self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
            self.assertIn(f'{PREFIX}NOT COMPARED:', result.stderr)
            self.assertIn('holds no commit', result.stderr)

        with self.subTest(case='missing-cmake'):
            repo, base = self.make_repo()
            self.git(repo, 'rm', '-q', 'tests/CMakeLists.txt')
            head = self.commit_all(repo, 'Cut CMakeLists.txt')
            result = self.run_guard(repo, self.pr_env(repo, base, head))
            self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
            self.assertIn(f'{PREFIX}NOT COMPARED:', result.stderr)

        with self.subTest(case='build-host-base-var'):
            repo, base = self.make_repo()
            self.append_row(repo / 'tests/test_alpha.cpp')
            self.commit_all(repo, 'Commit judged via PINEFORGE_DOC_REVERT_BASE')
            self.git(repo, 'checkout', '-q', '--detach')
            self.git(repo, 'branch', '-q', '-D', 'main')
            result = self.run_guard(repo, {'PINEFORGE_DOC_REVERT_BASE': base})
            self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
            self.assertIn('from=PINEFORGE_DOC_REVERT_BASE', result.stdout)
            self.assertIn(f'{PREFIX}FAIL tests/test_alpha.cpp:', result.stdout)

    def test_keyword_unit_restores_only_the_program_source(self) -> None:
        scripts_dir = str(Path(__file__).resolve().parent)
        if scripts_dir not in sys.path:
            sys.path.append(scripts_dir)
        import check_retired_test_sources

        cmake = '''set(TEST_SOURCES test_kw_alpha test_kw_row test_kw_twin)
list(REMOVE_ITEM TEST_SOURCES test_kw_alpha test_kw_row test_kw_twin)
pineforge_add_unit_test(test_kw_alpha NO_DEFAULT_ROW
    DEFINITIONS KW_ALPHA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROWS test_kw_row first TWINS test_kw_twin second)
'''
        retired, registered = check_retired_test_sources.evaluate_test_sources(cmake)
        self.assertEqual({'test_kw_alpha'}, registered)
        self.assertEqual({'test_kw_row', 'test_kw_twin'}, retired)

    def test_p1_real_cmake_retires_strategy_oca_and_keeps_live_twin(self) -> None:
        real_cmake = (ROOT / 'tests/CMakeLists.txt').read_text(encoding='utf-8')
        scripts_dir = str(Path(__file__).resolve().parent)
        if scripts_dir not in sys.path:
            sys.path.append(scripts_dir)
        import check_retired_test_sources

        retired, registered = check_retired_test_sources.evaluate_test_sources(real_cmake)
        self.assertIn('test_pyramiding_count_partial_drain', retired)
        self.assertNotIn('test_pyramiding_count_partial_drain', registered)
        self.assertNotIn('test_pyramiding_count_partial_drain_l4d', retired)
        self.assertIn('test_pyramiding_count_partial_drain_l4d', registered)
        self.assertEqual(
            check_retired_test_sources.live_twins('test_pyramiding_count_partial_drain', registered),
            ['tests/test_pyramiding_count_partial_drain_l4d.cpp'],
        )
        self.assertNotIn('test_timeframe', retired)
        self.assertIn('test_timeframe', registered)
        self.assertNotIn('test_chart_tf_security_split_feed', retired)
        self.assertIn('test_chart_tf_security_split_feed', registered)
        self.assertNotIn('test_trail_close_restart_no_fold_l4c', retired)
        self.assertIn('test_trail_close_restart_no_fold_l4c', registered)
        self.assertIn('test_native_reversal_contract', retired)

        seed_extra = {
            'tests/test_pyramiding_count_partial_drain.cpp': BASE_CPP,
            'tests/test_pyramiding_count_partial_drain_l4d.cpp': BASE_CPP,
        }
        with self.subTest(target='retired-pyramiding-count-partial-drain'):
            repo, base = self.make_repo(cmake_text=real_cmake, files=seed_extra)
            self.append_row(repo / 'tests/test_pyramiding_count_partial_drain.cpp')
            head = self.commit_all(repo, 'Add row to retired pyramiding_count_partial_drain')
            result = self.run_guard(repo, self.pr_env(repo, base, head))
            self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
            self.assertIn(f'{PREFIX}FAIL tests/test_pyramiding_count_partial_drain.cpp:', result.stdout)
            self.assertIn('tests/test_pyramiding_count_partial_drain_l4d.cpp', result.stdout)

        with self.subTest(target='live-pyramiding-count-partial-drain-l4d'):
            repo, base = self.make_repo(cmake_text=real_cmake, files=seed_extra)
            self.append_row(repo / 'tests/test_pyramiding_count_partial_drain_l4d.cpp')
            head = self.commit_all(repo, 'Add row to live pyramiding_count_partial_drain_l4d')
            result = self.run_guard(repo, self.pr_env(repo, base, head))
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn(f'{PREFIX}OK', result.stdout.splitlines())


if __name__ == '__main__':
    unittest.main()
