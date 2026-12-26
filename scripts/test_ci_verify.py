#!/usr/bin/env python3
"""Driver control-flow, config, aggregation, and receipt-reuse tests for ci_verify.

Dedicated guard tests, tool help, compiler identity, and VERSION are real. The scripted
driver has an explicit Git object inventory; a separate tiny Git fixture checks
real object discovery. Full engine configure/build/CTest is not substituted as a passing
root verification — those stages are scripted here so failure aggregation and
ordering can be asserted. Root must still run the actual profiles.
"""
from __future__ import annotations

import argparse
import ast
from dataclasses import replace
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import check_abi_receipt_skips
import ci_verify
from check_lanes_cmake_d import LITERAL_NAME_RE, unit_test_options, unit_test_rows
from cmake_test_includes import registration_statements
from test_native_live_equivalence_split import driver_probes
from ci_verify import (
    Completed,
    ConfigError,
    KERNEL_MIN_TESTS,
    LIVE_SANITIZERS_MIN_TESTS,
    PROFILES,
    RELEASE_MIN_TESTS,
    ROOT,
    SANITIZER_FLAG,
    SANITIZER_RUN_ENV,
    cmake_cache_definitions,
    cmake_configure_argv,
    ctest_row_count,
    ctest_rows,
    ctest_supports_junit,
    default_build_dir,
    default_runner,
    expected_version,
    main,
    native_include_independence_command,
    parse_args,
    source_guard_commands,
    validate_config,
)
from prepare_settlement_cpp_abi_base import (
    BASE_COMMIT,
    BASE_TREE,
    PRIOR_COMMIT,
    PRIOR_TREE,
    V13_COMMIT,
    V13_TREE,
    V14_COMMIT,
    V14_TREE,
    V15_FROZEN_COMMIT,
    V15_FROZEN_TREE,
    V16_FROZEN_COMMIT,
    V16_FROZEN_TREE,
    V18_FROZEN_COMMIT,
    V18_FROZEN_TREE,
    PROVIDERS,
    COPY_CACHE,
    authenticate_headers,
    compiler_identity,
    copied_cache,
    extract_tar,
    identity,
    receipt_matches_current,
    reusable_prepared_base,
)


_SENTINEL = object()
_PRIOR_OVERLAY_FLAG: object = _SENTINEL

# The campaign's per-profile floors, read from the one table in ci_verify so a
# test never restates a number the table owns. `FULL` is the overlay-present
# floor (every one of those rows must run); `ABSENT` is the public floor, the
# full population minus the pinned private-fixture rows that profile registers
# as SKIP placeholders without the overlay.
FULL_FLOOR = {name: entry[0] for name, entry in ci_verify.PRIVATE_FIXTURE_PROFILE_FLOORS.items()}
ABSENT_FLOOR = {name: entry[0] - entry[1]
                for name, entry in ci_verify.PRIVATE_FIXTURE_PROFILE_FLOORS.items()}
# Rows of a made-up run: more than any floor asks for, so that such a run fails only
# for the reason its test names.
MADE_UP_ROWS = max(*ci_verify.EXCLUDED_REGISTERED_MIN.values(), *FULL_FLOOR.values()) + 77

# Independent expectations for the lab's ctest-shard-union/v1 contract.
# Removing public rows lowers both floors equally. The gap is the number
# of pinned placeholders that skip without the overlay.
# Do not derive these from stage/floor helpers: mutations must turn them red.
# expectation corrected: 601/910 -> 595/904, because six public table rows are gone.
# expectation corrected: absent 595/295 -> 597/297, because two rows that read no private fixture run in public.
# expectation corrected: absent 597 -> 598 in Release, because the intrabar table runs in public, too.
LAB_SHARD_FLOORS = {'release': {False: 598, True: 904}, 'kernel': {False: 297, True: 326}}
# Transcribed ctestExcludeLabel(CI_VERIFY_PROFILES[profile]) results from
# pineforge-workflow campaign/src/remote/recipes.mjs:38-53, consumed by
# campaign/src/remote/shards.mjs, merged in b53dba5e44 (PR #211).
# Typed lab literals: never derive these from the engine's Profile rule.
LAB_SHARD_EXCLUDE = {
    'release': None,
    'debug': 'slow',
    'sanitizers': 'slow',
    'kernel': None,
    'native': None,
    'live-sanitizers': None,
    'live-tsan': None,
}
LAB_SHARD_GUARDS = frozenset((
    'source-guard-c-abi', 'source-guard-native-source', 'source-guard-broker-hash',
    'source-guard-pending-mirror', 'source-guard-native-versions', 'source-guard-native-c-surface',
    'source-guard-aggregate-versions', 'source-guard-adapter-spec-shadowing',
    'source-guard-dangling-comment-names', 'source-guard-run-failure-codes',
    'source-guard-run-failure-diff', 'source-guard-selected-window-ownership',
))
LAB_SHARD_EVERY = frozenset((
    'tool-versions', 'corpus-submodule-init', 'corpus-submodule-status', 'corpus-submodule-pin',
    'configure', 'profile-options', 'build', 'stale-binaries', 'native-binary',
    'ctest-list-all', 'ctest-list-shard', 'ctest', 'ctest-floor', 'ctest-shard-accounting',
))
LAB_SHARD_ABI = frozenset((
    'abi-base', 'abi-prior', 'abi-v13', 'abi-v14',
    'abi-v15-frozen', 'abi-v16-frozen', 'abi-v18-frozen',
))
LAB_RELEASE_PACKAGE = frozenset((
    'install', 'smoke-configure', 'smoke-build', 'smoke-version', 'smoke-version-check',
))
# Independent fixture labels, supplied to the command runner rather than
# copied from a produced summary. All profiles see the same labelled names.
SHARD_SLOW_FIXTURE_NAMES = ('test_ledger_history_scale_400k',
                            'test_position_tail_scale_out_100k')
SCRIPTED_SLOW_FIXTURE_NAMES = (*SHARD_SLOW_FIXTURE_NAMES, 'test_ci_verify_slice_1',
                               'test_chart_day_memo', 'test_native_cpp_versions')


def _guard_temp_environment() -> dict:
    """The temp area a REAL source guard runs with (`extra_env`).

    The ctest row pins TMPDIR to ``<build>/tmp`` (tests/CMakeLists.txt,
    ENVIRONMENT), and a ctest build dir is a child of the source tree, so the
    pin resolves inside the repository. check_native_cpp_versions.py refuses
    that -- 'system temporary directory is inside the repository', raised
    before it extracts a historical provider. Without the overlay the
    guard answers its pinned 77 before it ever needs a temp area.
    A real guard therefore runs with a temp area its own contract
    allows: the environment's own when it already lies outside the tree (a
    dev shell's TMPDIR under /var/folders), else the platform temp dir the
    row's pin replaced. The row's pinned TMPDIR still governs the harness's
    own tamper trees, which never leave the build dir.
    """
    repository = ROOT.resolve()
    current = Path(tempfile.gettempdir()).resolve()
    if current != repository and repository not in current.parents:
        return {'TMPDIR': str(current)}
    saved = tempfile.tempdir
    masked = {name: os.environ.pop(name)
              for name in ('TMPDIR', 'TEMP', 'TMP') if name in os.environ}
    try:
        tempfile.tempdir = None
        return {'TMPDIR': tempfile.gettempdir()}
    finally:
        tempfile.tempdir = saved
        os.environ.update(masked)


def guard_environment() -> dict:
    """The environment the harness hands a REAL source guard (`extra_env`).

    Two things in it are the guard's own to read. The temp area is the first
    (`_guard_temp_environment`). The overlay mode is the second: a guard
    reads PINEFORGE_PRIVATE_FIXTURES live
    (private_fixture_policy.private_fixtures_overlay). setUpModule removes the flag so that the
    scripted DRIVER runs in the fixture-absent world; that describes the
    driver, not the tree the guard reads. A suite started in the overlay job
    has the overlay files in the tree and the flag in its inherited
    environment, so a real guard is given back the flag the suite inherited:
    it judges the same tree under the same mode as when it is run directly. A
    test that set the flag itself (even to the empty, unset spelling) keeps its
    own value.
    """
    environment = _guard_temp_environment()
    if 'PINEFORGE_PRIVATE_FIXTURES' not in os.environ and _PRIOR_OVERLAY_FLAG is not _SENTINEL:
        environment['PINEFORGE_PRIVATE_FIXTURES'] = str(_PRIOR_OVERLAY_FLAG)
    return environment


def setUpModule():
    # The module describes the tree it runs on: the fixture-absent public
    # world. PINEFORGE_PRIVATE_FIXTURES must be absent because a real guard
    # whose private input the tree lacks exits 77 -- accepted only while the
    # overlay is absent (R2-F3). The overlay-present controls set the flag
    # themselves (overlay_present / RowFloorDriver). The scripted driver sees
    # that world; a real guard it runs gets the inherited flag back
    # (guard_environment).
    global _PRIOR_OVERLAY_FLAG
    _PRIOR_OVERLAY_FLAG = os.environ.get('PINEFORGE_PRIVATE_FIXTURES', _SENTINEL)
    os.environ.pop('PINEFORGE_PRIVATE_FIXTURES', None)


def tearDownModule():
    global _PRIOR_OVERLAY_FLAG
    if _PRIOR_OVERLAY_FLAG is not _SENTINEL:
        os.environ['PINEFORGE_PRIVATE_FIXTURES'] = str(_PRIOR_OVERLAY_FLAG)


def write_cache(path: Path, values: dict[str, str]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    lines = [f'{key}:STRING={value}' for key, value in values.items()]
    path.write_text('\n'.join(lines) + '\n')


def which_with_ccache(ccache: str | None):
    def which(name: str) -> str | None:
        if name == 'ccache':
            return ccache
        return shutil.which(name)
    return which


def ctest_output(total: int, skipped=(), not_run=(), disabled=()) -> bytes:
    """CTest 4.4's console shape for a run of `total` rows, as ci_verify reads it.

    Each skipped or not-run row prints its own result line during the run and
    is listed again after the closing summary, which counts it inside `total`
    (a skipped row as passed, a not-run row as failed). A disabled row is
    listed the same way but CTest leaves it out of `total`.
    """
    lines = ['Test project /scripted/build']
    for number, name in enumerate(skipped, 1):
        lines.append(f'{number:3}/{total} Test #{number}: {name} ........***Skipped   0.01 sec')
    for number, name in enumerate(not_run, len(skipped) + 1):
        lines.append(f'Unable to find executable: {name}')
        lines.append(f'{number:3}/{total} Test #{number}: {name} ........***Not Run   0.00 sec')
    if not_run:
        percent = min(99, (total - len(not_run)) * 100 // total)
        lines.append(f'\n{percent}% tests passed, {len(not_run)} tests failed out of {total}')
    else:
        lines.append(f'\n100% tests passed out of {total}')
    lines.append('\nTotal Test time (real) =   1.00 sec')
    if skipped or disabled:
        lines.append('\nThe following tests did not run:')
        lines += [f'\t{number:3} - {name} (Skipped)' for number, name in enumerate(skipped, 1)]
        lines += [f'\t{number:3} - {name} (Disabled)'
                  for number, name in enumerate(disabled, len(skipped) + 1)]
    if not_run:
        lines.append('\nThe following tests FAILED:')
        lines += [f'\t{number:3} - {name} (Not Run)'
                  for number, name in enumerate(not_run, len(skipped) + 1)]
        lines.append('Errors while running CTest')
    return ('\n'.join(lines) + '\n').encode()


def named_ctest_output(names, *, skipped=(), not_run=(), disabled=()) -> bytes:
    """Explicit result lines plus the existing closing-summary fixture."""
    total = len(names) - len(disabled)
    lines = []
    for number, name in enumerate(names, 1):
        result = ('***Not Run (Disabled)' if name in disabled else
                  '***Skipped' if name in skipped else
                  '***Not Run' if name in not_run else 'Passed')
        lines.append(f'{number}/{len(names)} Test #{number}: {name} ........{result} 0.01 sec\n')
    summary = ctest_output(total, skipped=skipped, not_run=not_run, disabled=disabled)
    # ctest_output already emits skipped/not-run result lines. Keep only its
    # summary and final lists so each actual result name occurs once.
    text = summary.decode()
    closing = re.search(r'\n\d+% tests passed', text)
    return (''.join(lines) + text[closing.start():]).encode()


def ctest_index_selection(argv, names):
    """Apply CTest's -I file: a one-based inclusive range, then individual numbers."""
    path = Path(argv[argv.index('-I') + 1])
    start, end, stride, *extra = map(int, path.read_text().split(','))
    indices = set(range(start, end + 1, stride)) | set(extra)
    return [name for number, name in enumerate(names, 1) if number in indices]


class Scripted:
    """Script the guard verdicts; the dedicated guard tests use the real tree."""

    def __init__(self, build_dir: Path, source: Path, profile: str = 'release', **exits):
        self.build_dir = Path(build_dir)
        self.source = Path(source)
        self.profile = profile
        self.exits = exits
        # Preserve explicit failures and named skips. Discovery, receipt and
        # floor scenarios need dispatch, not another scan of the same tree.
        self.exits.setdefault('private-fixture-paths', 0)
        for guard in LAB_SHARD_GUARDS:
            self.exits.setdefault(guard, 0)
        self.calls: list[list[str]] = []
        # Include discovery calls when checking every profile's dispatch.
        # The runner signature rejects any deadline keyword.
        self.invocations: list[list[str]] = []
        self.cxx = shutil.which('c++') or '/usr/bin/c++'
        self.secret_seen_in_argv = False

    def __call__(self, argv, *, extra_env=None, combine_stderr=True,
                 stream_output=False) -> Completed:
        argv = list(map(str, argv))
        if argv[0] == 'setarch':
            if argv[2] != '-R':
                raise AssertionError('ThreadSanitizer must disable ASLR only for its child')
            argv = argv[3:]
        self.invocations.append(argv)
        # Discovery invocations are asserted through Driver stages. Keep the
        # existing execution-call fixture stable for pre-existing tests.
        if argv[0] != 'ctest' or ('-N' not in argv and '--show-only=json-v1' not in argv):
            self.calls.append(argv)
        extra_env = extra_env or {}
        joined = ' '.join(argv)
        secret = os.environ.get('CI_VERIFY_TEST_SECRET')
        if secret and secret in joined:
            self.secret_seen_in_argv = True
        if argv[0] == 'ctest' and '--help' in argv:
            if self.exits.get('junit_help') == 'absent':
                return Completed(0, b'CTest help without junit\n', b'')
            return default_runner(argv, extra_env=None,
                                  combine_stderr=True, stream_output=False)
        if argv[0] in {'cmake', 'ctest', 'git'} and '--version' in argv:
            return default_runner(argv, extra_env=None,
                                  combine_stderr=True, stream_output=False)
        if argv[0] == 'git' and 'submodule' in argv:
            if 'update' in argv:
                return Completed(int(self.exits.get('corpus-submodule-init', 0)),
                                 b'corpus initialized\n', b'')
            if 'status' in argv:
                prefix = str(self.exits.get('corpus-submodule-prefix', ' '))
                return Completed(0, (prefix + 'b46cd80c247a53b19e23cb0c12c4451d624ce9a6 corpus\n').encode(), b'')
        if argv[0] == 'git' and 'lfs' in argv:
            return Completed(int(self.exits.get('corpus-live-feed', 0)), b'corpus LFS feed\n', b'')
        if argv[0] == 'git' and 'ls-files' in argv:
            # The public tree registers its rows in one file; what else lies
            # under tests/lanes.d is the overlay's.
            return Completed(int(self.exits.get('overlay-tracked-files', 0)),
                             b'tests/CMakeLists.txt\0tests/private_fixture_rows.txt\0', b'')
        if argv[0] == 'git' and 'cat-file' in argv:
            if V18_FROZEN_COMMIT + '^{commit}' in argv:
                key = 'v18-frozen-cat-file'
            elif V16_FROZEN_COMMIT + '^{commit}' in argv:
                key = 'v16-frozen-cat-file'
            elif V15_FROZEN_COMMIT + '^{commit}' in argv:
                key = 'v15-frozen-cat-file'
            elif V14_COMMIT + '^{commit}' in argv:
                key = 'v14-cat-file'
            elif V13_COMMIT + '^{commit}' in argv:
                key = 'v13-cat-file'
            elif PRIOR_COMMIT + '^{commit}' in argv:
                key = 'prior-cat-file'
            elif BASE_COMMIT + '^{commit}' in argv:
                key = 'cat-file'
            else:
                return Completed(128, b'', b'unknown fixture object\n')
            # Control-flow tests start with all providers present; individual
            # tests explicitly remove one. Never depend on checkout depth or
            # on a previous full verifier run having fetched old commits.
            return Completed(int(self.exits.get(key, 0)), b'', b'')
        if argv[0] == 'git' and 'fetch' in argv:
            key = self.provider_command_name(argv, 'fetch')
            return Completed(int(self.exits.get(key, 0)), b'fetched\n', b'')
        if any(Path(part).name == 'prepare_settlement_cpp_abi_base.py' for part in argv):
            key = self.provider_command_name(argv, 'prepare')
            if self.exits.get(key) == 'skip-77':
                # The absent-overlay shape: the preparer answers a missing
                # private-fixture manifest with the pinned literal and exit 77.
                return Completed(77, b'SKIP private fixtures not present: '
                                 b'tests/fixtures/native_cpp_abi/host-f736676/manifest.json\n', b'')
            return Completed(int(self.exits.get(key, 0)), b'prepared\n', b'')
        if any(Path(part).name == 'check_native_include_independence.py' for part in argv):
            return Completed(int(self.exits.get('native-include-independence', 0)),
                             b'native include independence\n', b'')
        if any(Path(part).name == 'check_kernel_residuals.py' for part in argv):
            return Completed(int(self.exits.get('kernel-residuals', 0)),
                             b'kernel residuals\n', b'')
        if any(Path(part).suffix == '.py' for part in argv):
            needles = {
                'private-fixture-paths': 'check_private_fixture_reads.py',
                'source-guard-c-abi': 'check_c_abi_runtime.py',
                'source-guard-native-source': 'test_native_source_guard.py',
                'source-guard-broker-hash': 'check_broker_state_hash_coverage.py',
                'source-guard-pending-mirror': 'gen_pending_order_mirror.py',
                'source-guard-native-versions': 'check_native_cpp_versions.py',
                'source-guard-native-c-surface': 'check_native_c_api_surface.py',
                'source-guard-aggregate-versions': 'check_aggregate_cpp_versions.py',
                'source-guard-adapter-spec-shadowing': 'check_adapter_spec_shadowing.py',
                'source-guard-dangling-comment-names': 'check_dangling_comment_names.py',
                'source-guard-run-failure-codes': 'check_run_failure_codes.py',
                'source-guard-run-failure-diff': 'gen_run_failure_catalog_diff.py',
                'source-guard-selected-window-ownership': 'check_selected_window_ownership.py',
            }
            for key, needle in needles.items():
                if key in self.exits and any(needle in part for part in argv):
                    if self.exits[key] == 'skip-77':
                        # The absent-overlay shape: exit 77 with the pinned
                        # literal naming the missing fixture path.
                        return Completed(77,
                                         b'SKIP private fixtures not present: '
                                         b'tests/fixtures/native_cpp_abi/host-fixture/headers.tar\n',
                                         b'')
                    return Completed(int(self.exits[key]), b'', b'injected source-guard failure\n')
            return default_runner(argv, extra_env=guard_environment(),
                                  combine_stderr=True, stream_output=False)
        if argv[0] == 'cmake' and '-S' in argv and 'smoke_consumer' in joined:
            return Completed(int(self.exits.get('smoke-configure', 0)), b'ok\n', b'')
        if argv[0] == 'cmake' and '-S' in argv:
            return self._configure()
        if argv[0] == 'cmake' and '--build' in argv and str(self.build_dir / 'ci-smoke') in argv:
            return Completed(int(self.exits.get('smoke-build', 0)), b'ok\n', b'')
        if argv[0] == 'cmake' and '--build' in argv:
            return self._build(argv)
        if argv[0] == 'cmake' and '--install' in argv:
            return self._install()
        if argv[0] == 'ctest':
            if 'ctest_shard_inventory' in self.exits:
                registry = self.exits['ctest_shard_inventory']
                names = list(registry)
                if '--show-only=json-v1' in argv:
                    # As CTest writes it: every row says through which files it
                    # was registered. A row of 'ctest_overlay_rows' came through
                    # a file under tests/lanes.d that calls the same function.
                    own = self.exits.get('ctest_overlay_rows', ())
                    document = {'tests': [{'name': name, 'command': self._row_command(name),
                                           'backtrace': 2 if name in (own or ()) else 0}
                                          for name in names]}
                    if own is not None:
                        document['backtraceGraph'] = {
                            'commands': ['add_test', 'include', 'pineforge_add_unit_test'],
                            'files': [str(self.source / 'tests/CMakeLists.txt'),
                                      str(self.source / 'tests/lanes.d/own-rows-of-the-overlay.cmake')],
                            'nodes': [{'file': 0}, {'file': 1, 'command': 1, 'line': 3, 'parent': 0},
                                      {'file': 0, 'command': 0, 'line': 9, 'parent': 1}]}
                    return Completed(0, json.dumps(document).encode())
                labelled = set(self.exits.get('ctest_shard_labelled', ()))
                if '-L' in argv:
                    names = [name for name in names if name in labelled]
                if '-LE' in argv:
                    names = [name for name in names if name not in labelled]
                if '-I' in argv:
                    names = ctest_index_selection(argv, names)
                if '-R' in argv:
                    expression = argv[argv.index('-R') + 1]
                    names = [name for name in names if re.search(expression, name)]
                if '-N' in argv:
                    numbers: dict[str, int] = {}
                    for number, name in enumerate(registry, 1):
                        numbers.setdefault(name, number)
                    listing = ''.join(f'Test #{numbers[name]}: {name}\n' for name in names)
                    return Completed(0, (listing + f'Total Tests: {len(names)}\n').encode())
                skipped = tuple(name for name in self.exits.get('ctest_skipped', ())
                                if name in names)
                return Completed(int(self.exits.get('ctest', 0)),
                                 named_ctest_output(names, skipped=skipped))
            if '--show-only=json-v1' in argv:
                if self.profile in ci_verify.LIVE_ONLY_PROFILES:
                    return Completed(0, json.dumps({'tests': [
                        {'name': name, 'command': self._row_command(name)}
                        for name in self._live_registry()
                    ]}).encode())
                names = {'native_live_help', 'test_live_json',
                         'test_native_live_startup', 'test_native_live_store',
                         'test_native_live_routing',
                         'test_native_example_batch', 'test_native_example_selected',
                         'test_native_live_equivalence_split'}
                if (self.source / 'runner' / 'transport.cpp').is_file():
                    names.add('test_native_live_websocket')
                names.update(ci_verify.runner_e2e_test_names(self.source))
                names.discard(self.exits.get('live_missing_test'))
                return Completed(0, json.dumps({'tests': [{'name': name}
                                  for name in sorted(names)]}).encode(), b'')
            if self.exits.get('actual_empty_ctest'):
                return default_runner(argv, extra_env=extra_env,
                                      combine_stderr=combine_stderr, stream_output=False)
            registered = self.exits.get(
                'ctest_registered',
                ci_verify.EXCLUDED_REGISTERED_MIN.get(
                    self.profile, ci_verify.profile_min_tests(
                        ci_verify.PROFILE[self.profile], self.source) or KERNEL_MIN_TESTS))
            if self.profile in ci_verify.LIVE_ONLY_PROFILES:
                registered = len(self._live_registry())
            labelled = self.exits.get('ctest_labelled', 5)
            if '-N' in argv:
                stage = ('ctest-list-excluded' if '-L' in argv else
                         'ctest-list-selected' if '-LE' in argv else 'ctest-list-all')
                count = (labelled if '-L' in argv else
                         registered - labelled if '-LE' in argv else registered)
                if self.exits.get(stage) == 'unreadable':
                    return Completed(0, b'CTest list has no total\n', b'')
                if self.exits.get(stage) == 'names-less':
                    # A listing whose count parses but carries no row names:
                    # the registry the pinned-rows-that-ran rule reads.
                    return Completed(0, f'Total Tests: {count}\n'.encode(), b'')
                # Every row a run scripts as skipped/not-run/disabled is
                # registered by its own row, exactly as a real `ctest -N`
                # lists it; the rest of the registry is filler names.
                names = list(self.exits.get('ctest_registered_names', ()))
                if self.profile in ci_verify.LIVE_ONLY_PROFILES:
                    names = list(self._live_registry())
                for implied in (self.exits.get('ctest_skipped', ()),
                                self.exits.get('ctest_not_run', ()),
                                self.exits.get('ctest_disabled', ())):
                    names += [name for name in implied if name not in names]
                if '-L' in argv:
                    names = list(SCRIPTED_SLOW_FIXTURE_NAMES[:labelled])
                else:
                    while len(names) < registered - labelled:
                        names.append(f'test_row_{len(names) + 1}')
                    if '-LE' not in argv:
                        names += list(SCRIPTED_SLOW_FIXTURE_NAMES[:labelled])
                while len(names) < count:
                    names.append(f'test_row_{len(names) + 1}')
                listing = ''.join(f'Test #{number}: {name}\n'
                                  for number, name in enumerate(names[:count], 1))
                return Completed(int(self.exits.get(stage, 0)),
                                 (listing + f'Total Tests: {count}\n').encode(), b'')
            env_ok = True
            if ci_verify.PROFILE[self.profile].sanitizers:
                env_ok = extra_env == SANITIZER_RUN_ENV
            if not env_ok:
                return Completed(1, b'', b'sanitizer env missing\n')
            # CTest's closing summary carries the row count the floor reads;
            # 'absent' scripts a run that never printed one. By default a
            # profile reports exactly its own floor. 'ctest_skipped' and
            # 'ctest_not_run' name rows of that count that did not run;
            # 'ctest_raw' scripts the output verbatim.
            if 'ctest_raw' in self.exits:
                return Completed(int(self.exits.get('ctest', 0)), self.exits['ctest_raw'], b'')
            default_rows = (registered - labelled if '-LE' in argv else
                            registered if self.profile in ci_verify.LIVE_ONLY_PROFILES else
                            ci_verify.profile_min_tests(
                                ci_verify.PROFILE[self.profile], self.source) or KERNEL_MIN_TESTS)
            rows = self.exits.get('ctest_rows', default_rows)
            if rows == 'absent':
                return Completed(int(self.exits.get('ctest', 0)), b'tests\n', b'')
            if self.profile in ci_verify.LIVE_ONLY_PROFILES and rows == registered:
                return Completed(int(self.exits.get('ctest', 0)), named_ctest_output(
                    self._live_registry(), skipped=self.exits.get('ctest_skipped', ()),
                    not_run=self.exits.get('ctest_not_run', ()),
                    disabled=self.exits.get('ctest_disabled', ())))
            summary = ctest_output(rows, self.exits.get('ctest_skipped', ()),
                                   self.exits.get('ctest_not_run', ()),
                                   self.exits.get('ctest_disabled', ()))
            return Completed(int(self.exits.get('ctest', 0)), summary, b'')
        if argv[0].endswith('smoke_version') or Path(argv[0]).name == 'smoke_version':
            stdout = str(self.exits.get('smoke-stdout', expected_version(self.source))).encode() + b'\n'
            stderr = str(self.exits.get('smoke-stderr', '')).encode()
            return Completed(int(self.exits.get('smoke-version', 0)), stdout, stderr)
        if Path(argv[0]).name == 'pineforge-live':
            return Completed(int(self.exits.get('native-help', 0)), b'usage\n', b'')
        if Path(argv[0]).name == 'test_native_live_websocket':
            return Completed(int(self.exits.get('require-websocket', 0)), b'ws\n', b'')
        if '--version' in argv:
            return Completed(0, b'version\n', b'')
        return Completed(1, b'', f'unhandled command: {argv}\n'.encode())

    def _row_command(self, name):
        if self.profile in ci_verify.LIVE_ONLY_PROFILES and name == 'test_native_live_websocket':
            return [str(self.build_dir / 'bin/test_native_live_websocket')]
        return self.exits.get('ctest_build_commands', {}).get(
            name, [str(self.build_dir / 'tests' / name)])

    def _live_registry(self):
        # A scripted registry has independently named rows, not a floor
        # masquerading as discovery. Count controls may pad, never trim it.
        names = {'native_live_help', 'test_live_json',
                 'test_native_live_startup', 'test_native_live_store', 'test_native_live_routing',
                 'test_native_example_batch', 'test_native_example_selected',
                 'test_native_live_equivalence_split'}
        if (self.source / 'runner/transport.cpp').is_file():
            names.add('test_native_live_websocket')
        names.update(ci_verify.runner_e2e_test_names(self.source))
        names.update(self.exits.get('ctest_registered_names', ()))
        for key in ('ctest_skipped', 'ctest_not_run', 'ctest_disabled'):
            names.update(self.exits.get(key, ()))
        count = self.exits.get('ctest_registered', ci_verify.profile_min_tests(
            ci_verify.PROFILE[self.profile], self.source))
        index = 0
        while len(names) < count:
            names.add(f'test_live_fixture_{index}')
            index += 1
        names.discard(self.exits.get('live_missing_test'))
        return tuple(sorted(names))

    def _cache_values(self) -> dict[str, str]:
        profile = ci_verify.PROFILE[self.profile]
        tutorial = 'ON' if profile.tutorial else 'OFF'
        live = 'ON' if profile.live_runner else 'OFF'
        sanitizers = 'ON' if profile.sanitizers else 'OFF'
        source_layer = 'OFF' if self.profile == 'kernel' else 'ON'
        examples = 'ON' if self.profile in {'release', 'kernel'} else 'OFF'
        build_type = profile.build_type
        values = {
            'CMAKE_HOME_DIRECTORY': str(self.source),
            'CMAKE_CXX_COMPILER': self.cxx,
            'CMAKE_C_COMPILER': self.cxx,
            'CMAKE_GENERATOR': 'Unix Makefiles',
            'CMAKE_BUILD_TYPE': build_type,
            'PINEFORGE_BUILD_TESTS': 'ON',
            'PINEFORGE_BUILD_TUTORIAL': tutorial,
            'PINEFORGE_BUILD_LIVE_RUNNER': live,
            'PINEFORGE_LIVE_TSAN': 'ON' if ci_verify.PROFILE[self.profile].thread_sanitizers else 'OFF',
            'PINEFORGE_BUILD_SOURCE_LAYER': source_layer,
            'PINEFORGE_LAB_ONLY_TESTS': self.exits.get('cache_lab_only_tests', 'OFF'),
            'PINEFORGE_ENABLE_SANITIZERS': sanitizers,
            'PINEFORGE_BUILD_EXAMPLES': examples,
            'PINEFORGE_REQUIRE_ABI_RECEIPTS': 'ON',
            'PINEFORGE_VERSION_SOURCE': 'FILE',
            'Python3_EXECUTABLE': self.exits.get('cache_python', sys.executable),
        }
        if self.exits.get('cache_version_source'):
            values['PINEFORGE_VERSION_SOURCE'] = self.exits['cache_version_source']
        if self.exits.get('launcher'):
            values['CMAKE_C_COMPILER_LAUNCHER'] = self.exits['launcher']
            values['CMAKE_CXX_COMPILER_LAUNCHER'] = self.exits['launcher']
        return values

    def _configure(self) -> Completed:
        code = int(self.exits.get('configure', 0))
        if code != 0:
            return Completed(code, b'', b'configure failed\n')
        write_cache(self.build_dir / 'CMakeCache.txt', self._cache_values())
        if self.exits.get('actual_empty_ctest'):
            # A real, empty CTest inventory proves the no-test exit policy.
            # Configure/build remain scripted; no engine executable is run.
            (self.build_dir / 'CTestTestfile.cmake').write_text('# deliberately empty inventory\n')
        # The selected builds: both live profiles, a sanitizers shard and the private
        # leg, release with the overlay (ci_verify.narrowed_private_release).
        if (self.profile in ci_verify.LIVE_ONLY_PROFILES
                or self.profile == 'sanitizers' and 'ctest_shard_inventory' in self.exits
                or (self.profile == 'release' and 'ctest_shard_inventory' in self.exits
                    and ci_verify.private_fixtures_overlay())):
            # Discovery and generated producers must describe the same rows.
            registry = self.exits.get('ctest_shard_inventory', ())
            if (self.profile in ci_verify.LIVE_ONLY_PROFILES
                    and 'ctest_shard_inventory' not in self.exits):
                registry = self._live_registry()
            target_names = self.exits.get('ctest_build_target_names', {})
            self.link_outputs = {
                target_names.get(name, name): self.build_dir / 'tests' / name for name in registry}
            self.link_outputs.update({
                'pineforge': self.build_dir / 'lib/libpineforge.a',
                'pineforge_kernel': self.build_dir / 'lib/libpineforge_kernel.a',
                'pineforge_window_plan': self.build_dir / 'lib/libpineforge_window_plan.so'})
            installed = ('pineforge', 'pineforge_kernel', 'pineforge_window_plan')
            if self.profile in ci_verify.LIVE_ONLY_PROFILES:
                self.link_outputs['pineforge-live'] = self.build_dir / 'bin/pineforge-live'
                if (self.source / 'runner/transport.cpp').is_file():
                    # The direct WebSocket gate and its CTest row share a
                    # real producer in this command-dispatch fixture.
                    self.link_outputs['test_native_live_websocket'] = (
                        self.build_dir / 'bin/test_native_live_websocket')
                installed += ('pineforge-live',)
            self.link_outputs.update({
                target: Path(path) for target, path in self.exits.get('ctest_build_outputs', {}).items()})
            directories = []
            for target, output in self.link_outputs.items():
                directory = self.build_dir / 'CMakeFiles' / (target + '.dir')
                directory.mkdir(parents=True, exist_ok=True)
                directories.append(str(directory))
                (directory / 'link.txt').write_text(f'c++ -o "{output}"\n')
            (self.build_dir / 'CMakeFiles/TargetDirectories.txt').write_text(
                '\n'.join(directories) + '\n')
            (self.build_dir / 'cmake_install.cmake').write_text('\n'.join(
                'file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib" '
                f'TYPE SHARED_LIBRARY FILES "{self.link_outputs[target]}")'
                for target in installed) + '\n')
        # 'example_commands' == 'absent' scripts a configure that wrote no
        # compile database at all.
        if self.exits.get('example_commands') != 'absent':
            commands = (self._library_compile_commands() + self._example_compile_commands()
                        + self._runner_compile_commands())
            (self.build_dir / 'compile_commands.json').write_text(json.dumps(commands))
        for role in ('e60', '0e', 'v13', 'v14', 'v15-frozen', 'v16-frozen', 'v18-frozen'):
            self._maybe_seed_abi_base(role)
        return Completed(0, b'configured\n', b'')

    def _library_compile_commands(self) -> list[dict]:
        """A real kernel translation unit, src/matrix.cpp, compiled into each of
        the two archives every profile builds, with the library's include
        directories; the sanitizers profile adds the PUBLIC sanitizer flag
        unless 'sanitizer_flag' is 'absent'. 'library_commands' == 'none'
        scripts a database without them."""
        if self.exits.get('library_commands') == 'none':
            return []
        flag = ''
        if (ci_verify.PROFILE[self.profile].sanitizers and
                self.exits.get('sanitizer_flag') != 'absent'):
            flag = ' ' + SANITIZER_FLAG
        unit = self.source / 'src/matrix.cpp'
        commands = []
        for target in ('pineforge', 'pineforge_kernel'):
            obj = f'CMakeFiles/{target}.dir/src/matrix.cpp.o'
            commands.append({
                'directory': str(self.build_dir),
                'file': str(unit),
                'output': obj,
                'command': f'{self.cxx} -I{self.source}/include -I{self.build_dir}/include '
                           f'-I{self.source}/src -O2{flag} -o {obj} -c {unit}',
            })
        return commands

    def _example_compile_commands(self) -> list[dict]:
        """The compiles of examples/native sources, as CMake emits them: two
        example_* targets where the profile builds the examples, and the live
        runner's two MODULE builds of example sources where it builds the
        runner. Every one strips Release's NDEBUG with -UNDEBUG unless
        'example_ndebug' names its target; 'example_commands' == 'none'
        scripts a database without any."""
        if self.exits.get('example_commands') == 'none':
            return []
        examples = self.source / 'examples/native'
        rows = []
        if ci_verify.PROFILE[self.profile].live_runner:
            rows += [('runner', target, f'__/examples/native/{source}', source, ' -fPIC')
                     for target, source in (('native_market_example', 'native_market_strategy.cpp'),
                                            ('native_selected_example',
                                             'native_selected_strategy.cpp'))]
        if self.profile in ci_verify.EXAMPLES_PROFILES:
            rows += [('examples/native', target, source, source, '')
                     for target, source in (('example_hello_kernel', 'hello_kernel.cpp'),
                                            ('example_hello_kernel_c', 'hello_kernel_c.c'))]
        commands = []
        for directory, target, object_path, source, extra in rows:
            if ci_verify.PROFILE[self.profile].thread_sanitizers:
                extra += ' -fsanitize=thread -fno-omit-frame-pointer'
            elif ci_verify.PROFILE[self.profile].sanitizers:
                extra += ' ' + SANITIZER_FLAG + ' -fno-omit-frame-pointer'
            undebug = '' if self.exits.get('example_ndebug') == target else ' -UNDEBUG'
            obj = f'CMakeFiles/{target}.dir/{object_path}.o'
            commands.append({
                'directory': str(self.build_dir / directory),
                'file': str(examples / source),
                'output': f'{directory}/{obj}',
                'command': f'{self.cxx} -O3 -DNDEBUG -ffp-contract=off{extra}{undebug} -o '
                           f'{obj} -c {examples}/{source}',
            })
        return commands

    def _runner_compile_commands(self) -> list[dict]:
        if self.profile not in ci_verify.LIVE_ONLY_PROFILES:
            return []
        commands = []
        for unit in ci_verify.runner_translation_units(self.source):
            if self.exits.get('runner_command_missing') == unit.name:
                continue
            sanitizer = '-fsanitize=thread' if self.profile == 'live-tsan' else SANITIZER_FLAG
            flags = sanitizer + ' -fno-omit-frame-pointer'
            if self.exits.get('runner_flag_missing') == unit.name:
                flags = '-fno-omit-frame-pointer'
            obj = f'runner/CMakeFiles/runner_{unit.stem}.dir/{unit.name}.o'
            commands.append({'directory': str(self.build_dir), 'file': str(unit),
                             'output': obj,
                             'arguments': [self.cxx, *flags.split(), '-o', obj, '-c', str(unit)]})
        return commands

    def _build(self, argv) -> Completed:
        code = int(self.exits.get('build', 0))
        if code != 0:
            return Completed(code, b'', b'build failed\n')
        if hasattr(self, 'link_outputs'):
            targets = (argv[argv.index('--target') + 1:] if '--target' in argv
                       else self.link_outputs)
            for target in targets:
                product = self.link_outputs[target]
                if target == self.exits.get('ctest_build_omit_output'):
                    continue
                product.parent.mkdir(parents=True, exist_ok=True)
                product.write_bytes(b'command-dispatch fixture, not an engine binary\n')
        # Both archives every profile builds. 'stale_archive' names one the
        # scripted build leaves older than the sources it is compiled from.
        for name in ('libpineforge.a', 'libpineforge_kernel.a'):
            archive = self.build_dir / 'lib' / name
            archive.parent.mkdir(parents=True, exist_ok=True)
            archive.write_bytes(b'!<arch>\nci-verify-test\n')
            if self.exits.get('stale_archive') == name:
                os.utime(archive, (1, 1))
        if ci_verify.PROFILE[self.profile].live_runner or self.exits.get('create_native_binaries'):
            binary = self.build_dir / 'bin' / 'pineforge-live'
            binary.parent.mkdir(parents=True, exist_ok=True)
            binary.write_bytes(b'live')
            if (self.source / 'runner' / 'transport.cpp').is_file():
                ws = self.build_dir / 'bin' / 'test_native_live_websocket'
                ws.write_bytes(b'ws')
        if self.exits.get('omit_ws_binary'):
            ws = self.build_dir / 'bin' / 'test_native_live_websocket'
            if ws.exists():
                ws.unlink()
        return Completed(0, b'built\n', b'')

    def _install(self) -> Completed:
        code = int(self.exits.get('install', 0))
        if code != 0:
            return Completed(code, b'', b'install failed\n')
        prefix = self.build_dir / 'ci-install'
        (prefix / 'lib' / 'cmake' / 'PineForge').mkdir(parents=True, exist_ok=True)
        if ci_verify.PROFILE[self.profile].live_runner:
            help_bin = prefix / 'bin' / 'pineforge-live'
            help_bin.parent.mkdir(parents=True, exist_ok=True)
            help_bin.write_bytes(b'live')
        (self.build_dir / 'ci-smoke').mkdir(parents=True, exist_ok=True)
        (self.build_dir / 'ci-smoke' / 'smoke_version').write_bytes(b'smoke')
        return Completed(0, b'installed\n', b'')

    def _maybe_seed_abi_base(self, role: str) -> None:
        key = {'e60': 'base', '0e': 'prior', 'v13': 'v13', 'v14': 'v14',
               'v15-frozen': 'v15_frozen', 'v16-frozen': 'v16_frozen',
               'v18-frozen': 'v18_frozen'}[role]
        kind = self.exits.get('preexisting_' + key)
        if not kind:
            return
        provider = PROVIDERS[role]
        output = self.build_dir / provider['default_output']
        output.mkdir(parents=True, exist_ok=True)
        (output / 'sentinel').write_text('keep\n')
        if kind == 'no-receipt':
            return
        archive = output / 'build' / 'lib' / 'libpineforge.a'
        headers = output / provider['headers_name']
        generated = output / 'build' / 'include' / 'pineforge' / 'version.h'
        archive.parent.mkdir(parents=True, exist_ok=True)
        generated.parent.mkdir(parents=True, exist_ok=True)
        archive.write_bytes(b'!<arch>\nbase\n')
        headers.write_bytes(b'headers')
        generated.write_text('#define PINEFORGE_VERSION_STRING "0.14.0"\n')
        compiler = compiler_identity(self.cxx)
        cache = copied_cache(self._cache_values())
        if kind == 'mismatch':
            cache = dict(cache)
            cache['PINEFORGE_VERSION_SOURCE'] = 'AUTO'
        receipt = {
            'schemaVersion': 'pineforge-settlement-abi-base/v1',
            'commit': provider['commit'],
            'tree': provider['tree'],
            'archive': 'build/lib/libpineforge.a',
            'archiveSha256': identity(archive)['sha256'],
            'headers': headers.name,
            'headersSha256': identity(headers)['sha256'],
            'generatedInclude': 'build/include',
            'generatedHeaderSha256': identity(generated)['sha256'],
            'compiler': compiler,
            'copiedCurrentCache': cache,
        }
        (output / 'receipt.json').write_text(json.dumps(receipt, indent=2, sort_keys=True) + '\n')

    @staticmethod
    def provider_command_name(argv: list[str], suffix: str) -> str:
        for commit, prefix in ((V18_FROZEN_COMMIT, 'v18-frozen-'), (V16_FROZEN_COMMIT, 'v16-frozen-'), (V15_FROZEN_COMMIT, 'v15-frozen-'), (V14_COMMIT, 'v14-'), (V13_COMMIT, 'v13-'),
                               (PRIOR_COMMIT, 'prior-')):
            if commit in argv:
                return prefix + suffix
        return suffix

    def names(self) -> list[str]:
        names = []
        for argv in self.calls:
            if argv[0] == 'cmake' and '--build' in argv and 'ci-smoke' not in ''.join(argv):
                names.append('build')
            elif argv[0] == 'cmake' and '--install' in argv:
                names.append('install')
            elif argv[0] == 'ctest' and '--test-dir' in argv:
                names.append('ctest')
            elif argv[0] == 'git' and 'fetch' in argv:
                names.append(self.provider_command_name(argv, 'fetch'))
            elif any(Path(part).name == 'prepare_settlement_cpp_abi_base.py' for part in argv):
                names.append(self.provider_command_name(argv, 'prepare'))
            elif argv[0] == 'cmake' and '-S' in argv and 'smoke_consumer' in ''.join(argv):
                names.append('smoke-configure')
            elif Path(argv[0]).name == 'smoke_version':
                names.append('smoke-version')
            elif Path(argv[0]).name == 'test_native_live_websocket':
                names.append('require-websocket')
        return names


def run_driver(profile: str, build_dir: Path, scripted: Scripted, extra: list[str] | None = None,
               which=shutil.which) -> int:
    argv = [profile, '--build-dir', str(build_dir), '--jobs', '2', *(extra or [])]
    return main(argv, runner=scripted, stream_output=False, which=which)


def load_summary(build_dir: Path) -> dict:
    return json.loads((build_dir / 'ci-summary.json').read_text())


def stage_names(summary: dict) -> list[str]:
    return [stage['name'] for stage in summary['stages']]


def failure_stages(summary: dict) -> list[str]:
    return [item['stage'] for item in summary['failures']]


def failure_report(summary: dict, build_dir: Path) -> str:
    """A run's failure records, then the own log of each failed stage.

    A stage's log (ci-logs/<stage>.log, the record's 'log' key) sits under the
    run's temporary build dir, which is removed when the test returns, so only
    what an assertion message carries outlives a red run. The record names the
    exit code; the log holds the guard's own cause line.
    """
    parts = [repr(summary['failures'])]
    for item in summary['failures']:
        log = item.get('log')
        path = build_dir / log if log else None
        text = (path.read_text(errors='replace') if path is not None and path.is_file()
                else '(no log file)')
        parts.append(f"--- {item['stage']}: {log} ---\n{text}")
    return '\n'.join(parts)


class ConfigValidation(unittest.TestCase):
    def test_ctest_shard_rejects_each_invalid_index_count_and_syntax(self):
        for value in ('0/4', '5/4', '1/9', '9/9', '-1/4', '1/0',
                      '1/-1', '1', '1/2/3', 'one/4', '1/one', '1.0/4', '1/04'):
            with self.subTest(shard=value):
                with self.assertRaises(ConfigError):
                    parse_args(['debug', '--ctest-shard', value])
        self.assertEqual(main(['debug', '--ctest-shard', '5/4']), 2)
        self.assertEqual(main(['debug', '--ctest-shard', '1/9']), 2)
        self.assertIsNone(parse_args(['debug']).ctest_shard)
        for count in range(1, 9):
            for index in range(1, count + 1):
                args = parse_args(['debug', '--ctest-shard', f'{index}/{count}'])
                self.assertEqual((args.ctest_shard.index, args.ctest_shard.count), (index, count))

    def test_unknown_profile(self):
        with self.assertRaises(ConfigError):
            parse_args(['relaxed'])
        self.assertEqual(main(['relaxed']), 2)

    def test_native_live_profiles_accept_ctest_shard_two_of_four(self):
        for profile in ('native', 'live-sanitizers', 'live-tsan'):
            with self.subTest(profile=profile):
                cfg = validate_config(
                    parse_args([profile, '--ctest-shard', '2/4']),
                    which=lambda name: '/fixture/bin/' + name)
                self.assertEqual(cfg.profile.name, profile)
                self.assertEqual(cfg.ctest_shard, ci_verify.CTestShard(2, 4))
                self.assertIsNone(cfg.exclude_label)
                self.assertEqual(cfg.min_tests,
                                 ci_verify.profile_min_tests(ci_verify.PROFILE[profile], ROOT))
        self.assertEqual(ci_verify.CTEST_SHARD_PROFILES, {
            'release', 'debug', 'sanitizers', 'kernel', 'native', 'live-sanitizers', 'live-tsan',
        })

    def test_unknown_profile_still_refuses_a_valid_ctest_shard(self):
        argv = ['relaxed', '--ctest-shard', '2/4']
        with self.assertRaisesRegex(ConfigError, "argument profile: invalid choice: 'relaxed'"):
            parse_args(argv)
        self.assertEqual(main(argv), 2)

    def test_future_profile_cannot_inherit_multi_shard_support(self):
        future = ci_verify.Profile('future-profile', 'Release', False, False, True, True)
        with mock.patch.object(ci_verify, 'PROFILES', (*PROFILES, future.name)), \
                mock.patch.dict(ci_verify.PROFILE, {future.name: future}):
            with self.assertRaises(ConfigError) as refused:
                validate_config(parse_args([future.name, '--ctest-shard', '2/4']))
        self.assertEqual(
            str(refused.exception),
            '--ctest-shard with N > 1 requires release, debug, sanitizers, kernel, '
            'native, live-sanitizers or live-tsan')

    def test_unknown_argument_is_rejected(self):
        with self.assertRaises(ConfigError):
            parse_args(['release', '--skip-tests'])
        self.assertEqual(main(['release', '--skip-tests']), 2)

    def test_jobs_range(self):
        with self.assertRaisesRegex(ConfigError, '--jobs'):
            validate_config(parse_args(['release', '--jobs', '0']))
        with self.assertRaisesRegex(ConfigError, '--jobs'):
            validate_config(parse_args(['release', '--jobs', '99']))
        self.assertEqual(main(['release', '--jobs', '0']), 2)

    def test_require_websocket_only_native(self):
        with self.assertRaisesRegex(ConfigError, 'native'):
            validate_config(parse_args(['release', '--require-websocket']))
        self.assertEqual(main(['debug', '--require-websocket']), 2)

    def test_exclude_label_is_a_simple_ctest_label(self):
        cfg = validate_config(parse_args(
            ['release', '--build-dir', 'build-ci-x', '--exclude-label', 'l4-pending']))
        self.assertEqual(cfg.exclude_label, 'l4-pending')
        with self.assertRaisesRegex(ConfigError, 'exclude-label'):
            validate_config(parse_args(['release', '--exclude-label', 'bad label']))

    def test_debug_build_types_default_to_excluding_slow(self):
        for profile in ('debug', 'sanitizers'):
            with self.subTest(profile=profile):
                cfg = validate_config(parse_args([profile]))
                self.assertEqual(cmake_cache_definitions(cfg)['CMAKE_BUILD_TYPE'], 'Debug')
                self.assertEqual(cfg.exclude_label, 'slow')
                command = ci_verify.ctest_command(cfg, cfg.build_dir, jobs=1, junit=False)
                self.assertEqual(command[command.index('-LE') + 1], 'slow')

    def test_release_kernel_native_and_live_only_have_no_default_exclusion(self):
        for profile in ('release', 'kernel', 'native', 'live-sanitizers', 'live-tsan'):
            with self.subTest(profile=profile):
                cfg = validate_config(parse_args([profile]))
                self.assertIsNone(cfg.exclude_label)
                self.assertNotIn('-LE', ci_verify.ctest_command(
                    cfg, cfg.build_dir, jobs=1, junit=False))

    def test_default_exclusion_follows_build_type_for_a_future_profile(self):
        future = ci_verify.Profile('future-profile', 'Debug', False, False, True, True)
        with mock.patch.object(ci_verify, 'PROFILES', (*PROFILES, future.name)):
            for build_type in ('Debug', 'Release', 'RelWithDebInfo', 'MinSizeRel'):
                with self.subTest(build_type=build_type):
                    profile = replace(future, build_type=build_type)
                    with mock.patch.dict(ci_verify.PROFILE, {future.name: profile}):
                        cfg = validate_config(parse_args([future.name]))
                    self.assertEqual(cmake_cache_definitions(cfg)['CMAKE_BUILD_TYPE'], build_type)
                    command = ci_verify.ctest_command(cfg, cfg.build_dir, jobs=1, junit=False)
                    if build_type == 'Debug':
                        self.assertEqual(cfg.exclude_label, 'slow')
                        self.assertEqual(command[command.index('-LE') + 1], 'slow')
                        self.assertEqual(ci_verify.Driver(cfg).summary['excludeLabel'], 'slow')
                    else:
                        self.assertIsNone(cfg.exclude_label)
                        self.assertNotIn('-LE', command)
        for name in ('debug', 'sanitizers'):
            with self.subTest(profile=name, build_type='Release'):
                profile = replace(ci_verify.PROFILE[name], build_type='Release')
                with mock.patch.dict(ci_verify.PROFILE, {name: profile}):
                    cfg = validate_config(parse_args([name]))
                self.assertIsNone(cfg.exclude_label)
                self.assertNotIn('-LE', ci_verify.ctest_command(
                    cfg, cfg.build_dir, jobs=1, junit=False))

    def test_explicit_label_overrides_the_profile_default_where_valid(self):
        for profile in ('debug', 'release', 'sanitizers', 'kernel', 'native'):
            with self.subTest(profile=profile):
                cfg = validate_config(parse_args([profile, '--exclude-label', 'custom-label']))
                self.assertEqual(cfg.exclude_label, 'custom-label')
                command = ci_verify.ctest_command(cfg, cfg.build_dir, jobs=1, junit=False)
                self.assertEqual(command[command.index('-LE') + 1], 'custom-label')
        for profile in ('live-sanitizers', 'live-tsan'):
            with self.subTest(profile=profile):
                with self.assertRaisesRegex(ConfigError, 'every runner row'):
                    validate_config(parse_args([profile, '--exclude-label', 'slow']))
        for label in ('', ' '):
            with self.subTest(label=label), self.assertRaisesRegex(ConfigError, 'simple CTest label'):
                validate_config(parse_args(['debug', '--exclude-label', label]))

    def test_ccache_requires_installed_tool(self):
        args = parse_args(['release', '--ccache'])
        with self.assertRaisesRegex(ConfigError, 'ccache'):
            validate_config(args, which=which_with_ccache(None))
        self.assertEqual(main(['release', '--ccache'], which=which_with_ccache(None)), 2)

    def test_ccache_binds_compiler_launchers(self):
        launcher = '/usr/bin/true'
        cfg = validate_config(parse_args(['release', '--ccache', '--build-dir', 'build-ci-x']),
                              which=which_with_ccache(launcher))
        values = cmake_cache_definitions(cfg)
        resolved = str(Path(launcher).resolve())
        self.assertEqual(values['CMAKE_C_COMPILER_LAUNCHER'], resolved)
        self.assertEqual(values['CMAKE_CXX_COMPILER_LAUNCHER'], resolved)
        self.assertEqual(values['PINEFORGE_VERSION_SOURCE'], 'FILE')

    def test_curl_dir_must_exist(self):
        missing = ROOT / 'definitely-missing-curl-dir'
        with self.assertRaisesRegex(ConfigError, 'curl-dir'):
            validate_config(parse_args(['native', '--curl-dir', str(missing)]))

    def test_default_build_dirs_are_profile_isolated(self):
        for name in ('release', 'debug', 'sanitizers', 'native', 'kernel'):
            self.assertEqual(default_build_dir(ROOT, name), ROOT / f'build-ci-{name}')
            args = parse_args([name], source=ROOT)
            self.assertEqual(Path(args.build_dir), ROOT / f'build-ci-{name}')

    def test_build_dir_cannot_be_source_root(self):
        with self.assertRaisesRegex(ConfigError, 'source root'):
            validate_config(parse_args(['release', '--build-dir', str(ROOT)]))


class RowFloorConfig(unittest.TestCase):
    def shard_driver(self, profile='sanitizers', shard='1/2', extra=()):
        temporary = tempfile.TemporaryDirectory(prefix='ci-shard-accounting-')
        self.addCleanup(temporary.cleanup)
        argv = [profile, '--build-dir', temporary.name, *extra]
        if shard is not None:
            argv += ['--ctest-shard', shard]
        cfg = ci_verify.build_config(argv, which=lambda name: '/fixture/bin/' + name,
                                     stream_output=False)
        return ci_verify.Driver(cfg)

    @staticmethod
    def discovery(names):
        listing = ''.join(f'Test #{index}: {name}\n' for index, name in enumerate(names, 1))
        return Completed(0, (listing + f'Total Tests: {len(names)}\n').encode())

    def test_unsharded_summary_and_ctest_command_keep_the_existing_contract(self):
        driver = self.shard_driver('native', shard=None)
        self.assertEqual(set(driver.summary), {
            'schemaVersion', 'status', 'profile', 'source', 'buildDir', 'installPrefix',
            'smokeDir', 'jobs', 'generator', 'ccache', 'requireWebsocket', 'curlDir',
            'minTests', 'excludeLabel', 'ctestRegistered', 'ctestSelected', 'ctestRows',
            'ctestTotal', 'ctestSkipped', 'ctestNotRun', 'ctestDisabled', 'versionSource',
            'cmakeDefinitions', 'expectedVersion', 'actualVersion', 'exitCode', 'abi',
            'abiPrior', 'abiV13', 'abiV14', 'abiV15Frozen', 'abiV16Frozen', 'abiV18Frozen',
            'stages', 'failures',
        })
        self.assertEqual(ci_verify.ctest_command(driver.cfg, driver.cfg.build_dir,
                                                jobs=4, junit=False),
                         ['ctest', '--test-dir', str(driver.cfg.build_dir),
                          '--output-on-failure', '--no-tests=error',
                          '--parallel', '4', '--timeout', '0'])

    def test_sharded_full_floors_bind_registry_in_both_fixture_worlds(self):
        # The sharded private leg (release with the overlay) is not a case: no recipe shards it; test_green_overlay_present_all_private_rows_run and test_kernel_and_release_carry_a_row_floor_and_the_others_do_not hold it unsharded.
        for profile, overlay in (('release', False), ('kernel', False), ('kernel', True)):
            with self.subTest(profile=profile, overlay=overlay):
                with mock.patch.dict(os.environ, {'PINEFORGE_PRIVATE_FIXTURES':
                                                 '1' if overlay else ''}):
                    driver = self.shard_driver(profile)
                    floor = LAB_SHARD_FLOORS[profile][overlay]
                    registry = tuple(f'public_{index}' for index in range(floor - 1))
                    selected = registry[:1]
                    with mock.patch.object(driver, 'pinned_private_fixture_rows',
                                           return_value=frozenset()):
                        driver.enforce_sharded_test_floor(
                            Completed(0, named_ctest_output(selected)),
                            registry, registry, selected)
                self.assertIn('ctest-floor', failure_stages(driver.summary))
                self.assertTrue(any('below the floor' in failure.get('error', '')
                                    for failure in driver.failures))

    def test_sharded_registry_capacity_cannot_count_a_pinned_placeholder_as_public(self):
        for profile in ('release', 'kernel'):
            for missing in (False, True):
                with self.subTest(profile=profile, missing=missing):
                    driver = self.shard_driver(profile)
                    public = tuple(f'public_{index}' for index in
                                   range(LAB_SHARD_FLOORS[profile][False] - int(missing)))
                    registry = (*public, 'private')
                    with mock.patch.object(driver, 'pinned_private_fixture_rows',
                                           return_value=frozenset({'private'})):
                        driver.enforce_sharded_test_floor(
                            Completed(0, named_ctest_output(public[:1])),
                            registry, registry, public[:1])
                    self.assertEqual('ctest-floor' in failure_stages(driver.summary), missing)

    def test_sharded_contract_permits_only_the_declared_debug_build_exclusion(self):
        for profile in ('debug', 'sanitizers'):
            for extra in ((), ('--exclude-label', 'slow')):
                with self.subTest(profile=profile, extra=extra):
                    driver = self.shard_driver(profile, extra=extra)
                    self.assertEqual(driver.cfg.exclude_label, 'slow')
        for profile, label in (('release', 'slow'), ('kernel', 'slow'),
                               ('debug', 'custom-label'), ('sanitizers', 'custom-label')):
            with self.subTest(profile=profile):
                with self.assertRaisesRegex(ConfigError, 'declared Debug-build-type exclusion'):
                    self.shard_driver(profile, extra=('--exclude-label', label))
        with self.assertRaisesRegex(ConfigError, 'declared Debug-build-type exclusion'):
            self.shard_driver('native', extra=('--exclude-label', 'slow'))
        for profile in ('live-sanitizers', 'live-tsan'):
            with self.subTest(profile=profile):
                with self.assertRaisesRegex(ConfigError, 'every runner row'):
                    self.shard_driver(profile, extra=('--exclude-label', 'slow'))

    def test_sharded_config_cannot_divide_or_lower_the_lab_profile_floor(self):
        # The sharded private leg (release with the overlay) is not a case: no recipe shards it; test_green_overlay_present_all_private_rows_run and test_kernel_and_release_carry_a_row_floor_and_the_others_do_not hold it unsharded.
        for profile, overlay in (('release', False), ('kernel', False), ('kernel', True)):
            floor = LAB_SHARD_FLOORS[profile][overlay]
            with self.subTest(profile=profile, overlay=overlay):
                with mock.patch.dict(os.environ, {'PINEFORGE_PRIVATE_FIXTURES':
                                                 '1' if overlay else ''}):
                    for lowered in (floor // 4, floor - 1):
                        with self.assertRaisesRegex(ConfigError, 'undivided profile floor'):
                            self.shard_driver(profile, shard='1/4',
                                              extra=('--min-tests', str(lowered)))
                    driver = self.shard_driver(profile, shard='1/4')
                    self.assertEqual(driver.summary['minTests'], floor)
                    raised = self.shard_driver(profile, shard='1/4',
                                               extra=('--min-tests', str(floor + 1)))
                    self.assertEqual(raised.summary['minTests'], floor + 1)

    def test_sharded_accounting_refuses_not_run_disabled_and_unpermitted_skips(self):
        selection = ('a', 'b', *(f'public_{row}' for row in range(MADE_UP_ROWS)))
        registry = (*selection, *SHARD_SLOW_FIXTURE_NAMES)
        for category in ('not_run', 'disabled', 'skipped'):
            with self.subTest(category=category):
                driver = self.shard_driver(extra=('--min-tests', '1'))
                driver.summary['ctestExcludedNames'] = sorted(SHARD_SLOW_FIXTURE_NAMES)
                selected = ('a', 'b')
                output = named_ctest_output(selected, **{category: ('b',)})
                driver.enforce_sharded_test_floor(Completed(0, output),
                                                  registry, selection, selected)
                self.assertIn('ctest-floor', failure_stages(driver.summary))
        driver = self.shard_driver(extra=('--min-tests', '3'))
        driver.summary['ctestExcludedNames'] = sorted(SHARD_SLOW_FIXTURE_NAMES)
        with self.assertRaises(ValueError):
            ci_verify.ctest_shard_evidence(b'100% tests passed out of 2\n', ('a', 'b'))
        # Registry size, rather than the local count, clears an explicit floor.
        driver.enforce_sharded_test_floor(Completed(0, named_ctest_output(('a',))),
                                          registry, selection, ('a',))
        self.assertEqual(driver.failures, [])

    @staticmethod
    def platform_exclusion_cases(row):
        # Independent implementation of the documented SHA-256 owner formula;
        # do not ask the production partitioner which shard should see the row.
        owner = int(hashlib.sha256(row.encode('utf-8')).hexdigest(), 16) % 4 + 1
        for profile in ('debug', 'sanitizers'):
            for extra in ((), ('--exclude-label', 'slow')):
                for shard in (None, '1/1', f'{owner}/4'):
                    for overlay in (False, True):
                        yield profile, extra, shard, overlay

    def exercise_platform_exclusion(self, profile, extra, shard, overlay, *,
                                    host_platform, skipped=(), missing=()):
        # Names are independent fixtures, taken from CR-267's source contract,
        # never from the production allow-list or its predicate.
        selection = ('test_scratch_arena_jailed_seals', 'test_unlisted_platform_skip',
                     *(f'public_platform_{index}' for index in range(MADE_UP_ROWS)))
        excluded = SHARD_SLOW_FIXTURE_NAMES
        registry = (*selection, *excluded)

        def output(names):
            # Simulate external CTest results, including a truncated population
            # when requested. Never edit the accounting function's return value.
            emitted = tuple(name for name in names if name not in missing)
            return Completed(0, named_ctest_output(
                emitted, skipped=tuple(name for name in skipped if name in emitted)))

        def runner(argv, **kwargs):
            if '--help' in argv:
                return Completed(0, b'CTest help\n')
            names = registry
            if '-L' in argv:
                names = tuple(name for name in names if name in excluded)
            if '-LE' in argv:
                names = tuple(name for name in names if name not in excluded)
            if '-I' in argv:
                names = ctest_index_selection(argv, names)
            return self.discovery(names) if '-N' in argv else output(names)

        with mock.patch.dict(os.environ, {'PINEFORGE_PRIVATE_FIXTURES':
                                         '1' if overlay else ''}), \
                mock.patch.object(ci_verify.sys, 'platform', host_platform):
            driver = self.shard_driver(profile, shard=shard, extra=extra)
            if shard is None:
                driver.enforce_test_floor(
                    output(selection), registered=len(registry), selected=len(selection),
                    registered_names=frozenset(registry), excluded_names=frozenset(excluded))
            else:
                driver.cfg.runner = runner
                driver.run_sharded_ctest(driver.cfg.build_dir, 1,
                                          self.discovery(registry), self.discovery(selection))
        return driver

    def test_non_linux_seals_skip_is_permitted_for_default_and_explicit_exclusions(self):
        # m1: ignoring the table makes these otherwise-complete runs fail.
        row = 'test_scratch_arena_jailed_seals'
        for host in ('darwin', 'freebsd14'):
            for profile, extra, shard, overlay in self.platform_exclusion_cases(row):
                with self.subTest(host=host, profile=profile, extra=extra,
                                  shard=shard, overlay=overlay):
                    driver = self.exercise_platform_exclusion(
                        profile, extra, shard, overlay, host_platform=host, skipped=(row,))
                    self.assertEqual(driver.failures, [])
                    self.assertIsNone(driver.summary['minTests'])
                    self.assertEqual(driver.summary['ctestSkipped'], [row])
                    self.assertEqual(driver.summary['ctestNotRun'], [])
                    self.assertEqual(driver.summary['ctestDisabled'], [])
                    self.assertIn('ctest-exclusion' if shard in (None, '1/1')
                                  else 'ctest-floor', stage_names(driver.summary))

    def test_linux_seals_skip_is_refused_for_default_and_explicit_exclusions(self):
        # m2; the N > 1 cases also kill m4's old floorless skip bypass.
        row = 'test_scratch_arena_jailed_seals'
        for profile, extra, shard, overlay in self.platform_exclusion_cases(row):
            with self.subTest(profile=profile, extra=extra, shard=shard, overlay=overlay):
                driver = self.exercise_platform_exclusion(
                    profile, extra, shard, overlay, host_platform='linux', skipped=(row,))
                stage = 'ctest-exclusion' if shard in (None, '1/1') else 'ctest-floor'
                self.assertEqual(failure_stages(driver.summary), [stage])
                self.assertIsNone(driver.summary['minTests'])
                self.assertEqual(driver.summary['ctestSkipped'], [row])
                self.assertIn(row, driver.failures[0]['error'])

    def test_unlisted_skip_is_refused_for_default_and_explicit_exclusions(self):
        # m3: arithmetic alone must not authorize an arbitrary skipped row.
        # m4: debug/sanitizers have no default floor, including on N > 1.
        row = 'test_unlisted_platform_skip'
        for host in ('darwin', 'linux'):
            for profile, extra, shard, overlay in self.platform_exclusion_cases(row):
                with self.subTest(host=host, profile=profile, extra=extra,
                                  shard=shard, overlay=overlay):
                    driver = self.exercise_platform_exclusion(
                        profile, extra, shard, overlay, host_platform=host, skipped=(row,))
                    stage = 'ctest-exclusion' if shard in (None, '1/1') else 'ctest-floor'
                    self.assertEqual(failure_stages(driver.summary), [stage])
                    self.assertIsNone(driver.summary['minTests'])
                    self.assertEqual(driver.summary['ctestSkipped'], [row])
                    self.assertIn(row, driver.failures[0]['error'])

    def test_platform_seals_row_missing_from_results_is_refused(self):
        # An allowance is for an observed skip, never a credit for a missing row.
        row = 'test_scratch_arena_jailed_seals'
        for profile, extra, shard, overlay in self.platform_exclusion_cases(row):
            with self.subTest(profile=profile, extra=extra, shard=shard, overlay=overlay):
                driver = self.exercise_platform_exclusion(
                    profile, extra, shard, overlay, host_platform='darwin', missing=(row,))
                self.assertEqual(failure_stages(driver.summary),
                                 ['ctest-exclusion' if shard is None
                                  else 'ctest-shard-accounting'])
                if shard is None:
                    self.assertEqual(driver.summary['ctestSkipped'], [])
                    self.assertIn(f'selected {MADE_UP_ROWS + 2}, but ran {MADE_UP_ROWS + 1}',
                                  driver.failures[0]['error'])
                else:
                    self.assertIn('result names differ from the selected shard',
                                  driver.failures[0]['error'])

    def test_debug_min_tests_gates_execution_as_well_as_registration(self):
        # The registry clears both explicit bounds. The observed seals skip
        # leaves one row fewer than were selected, so a floor of all selected
        # rows must fail only the execution floor.
        selected = MADE_UP_ROWS + 2
        for profile in ('debug', 'sanitizers'):
            for label in ((), ('--exclude-label', 'slow')):
                for shard in (None, '1/1'):
                    for overlay in (False, True):
                        for floor in (selected - 1, selected):
                            with self.subTest(profile=profile, label=label, shard=shard,
                                              overlay=overlay, floor=floor):
                                driver = self.exercise_platform_exclusion(
                                    profile, (*label, '--min-tests', str(floor)), shard, overlay,
                                    host_platform='darwin',
                                    skipped=('test_scratch_arena_jailed_seals',))
                                self.assertEqual(driver.summary['minTests'], floor)
                                self.assertEqual(driver.summary['ctestRows'], selected - 1)
                                exclusion = next(stage for stage in driver.stages
                                                 if stage['name'] == 'ctest-exclusion')
                                self.assertEqual(exclusion['status'], 'passed')
                                self.assertEqual(failure_stages(driver.summary),
                                                 [] if floor < selected else ['ctest-floor'])
                                self.assertEqual(stage_names(driver.summary).count('ctest-floor'), 1)

    def test_debug_explicit_floor_one_of_one_supplies_the_required_union_proof(self):
        for profile in ('debug', 'sanitizers'):
            for label in ((), ('--exclude-label', 'slow')):
                with self.subTest(profile=profile, label=label):
                    summaries = self.shard_summaries(
                        1, profile=profile, extra=(*label, '--min-tests', str(MADE_UP_ROWS)))
                    self.assertIsNone(ci_verify.validate_ctest_shard_union(summaries))
                    self.assertEqual(summaries[0]['ctestRows'], MADE_UP_ROWS)
                    self.assertEqual(stage_names(summaries[0]).count('ctest-floor'), 1)

    def test_sharded_pinned_rows_cannot_run_without_fixtures_or_skip_with_them(self):
        for overlay in (False, True):
            with self.subTest(overlay=overlay):
                with mock.patch.dict(os.environ, {'PINEFORGE_PRIVATE_FIXTURES':
                                                 '1' if overlay else ''}):
                    driver = self.shard_driver('release')
                    output = named_ctest_output(
                        ('private',), skipped=('private',) if overlay else ())
                    with mock.patch.object(driver, 'pinned_private_fixture_rows',
                                           return_value=frozenset({'private'})):
                        driver.enforce_sharded_test_floor(
                            Completed(0, output), ('private', 'public'),
                            ('private', 'public'), ('private',))
                self.assertIn('ctest-private-fixtures' if overlay else 'ctest-floor',
                              failure_stages(driver.summary))
                self.assertTrue(any(
                    ('did not run' if overlay else 'pinned rows that ran') in
                    failure.get('error', '') for failure in driver.failures))
        for result in (frozenset(), OSError('missing pin file')):
            with self.subTest(pin=result):
                driver = self.shard_driver('kernel')
                kwargs = {'side_effect': result} if isinstance(result, OSError) else {
                    'return_value': result}
                with mock.patch.object(ci_verify, 'private_fixture_rows', **kwargs):
                    driver.enforce_sharded_test_floor(
                        Completed(0, named_ctest_output(('public',))),
                        ('public', 'other'), ('public', 'other'), ('public',))
                self.assertIn('ctest-floor', failure_stages(driver.summary))

    def test_shard_one_of_one_delegates_to_identical_unsharded_accounting(self):
        cases = (
            ('native', (), (), False),
            ('native', ('--min-tests', '3'), (), False),
            ('native', ('--min-tests', '1'), ('private',), False),
            ('release', ('--min-tests', '1'), ('private',), False),
            ('release', ('--min-tests', '1'), (), False),
            ('native', (), ('private',), True),
            ('debug', ('--exclude-label', 'slow'), (), False),
            ('sanitizers', (), (), False),
        )
        names = ('public', 'private')
        for profile, extra, skipped, overlay in cases:
            with self.subTest(profile=profile, extra=extra, skipped=skipped, overlay=overlay):
                excluded = (SHARD_SLOW_FIXTURE_NAMES
                            if profile in ('debug', 'sanitizers') else ())
                selected_names = names
                if excluded:
                    selected_names = (*names, *(f'public_fixture_{index}'
                                               for index in range(MADE_UP_ROWS)))
                discovery = self.discovery((*selected_names, *excluded))
                selection = self.discovery(selected_names)
                output = named_ctest_output(selected_names, skipped=skipped)
                with mock.patch.dict(os.environ, {'PINEFORGE_PRIVATE_FIXTURES':
                                                 '1' if overlay else ''}):
                    plain = self.shard_driver(profile, shard=None, extra=extra)
                    sharded = self.shard_driver(profile, shard='1/1', extra=extra)
                    def runner(argv, **kwargs):
                        if '--help' in argv:
                            return Completed(0, b'CTest help\n')
                        if '-L' in argv:
                            return self.discovery(excluded)
                        return selection if '-N' in argv else Completed(0, output)
                    sharded.cfg.runner = runner
                    with mock.patch.object(plain, 'pinned_private_fixture_rows',
                                           return_value=frozenset({'private'})), \
                         mock.patch.object(sharded, 'pinned_private_fixture_rows',
                                           return_value=frozenset({'private'})):
                        plain.enforce_test_floor(Completed(0, output),
                                                 registered=len(selected_names) + len(excluded),
                                                 selected=len(selected_names),
                                                 registered_names=frozenset(
                                                     (*selected_names, *excluded)),
                                                 excluded_names=frozenset(excluded))
                        sharded.run_sharded_ctest(sharded.cfg.build_dir, 1, discovery, selection)
                for key in ('ctestRows', 'ctestTotal', 'ctestSkipped',
                            'ctestNotRun', 'ctestDisabled'):
                    self.assertEqual(sharded.summary[key], plain.summary[key], key)
                self.assertEqual(failure_stages(sharded.summary), failure_stages(plain.summary))
                self.assertIn('ctest-shard-accounting', stage_names(sharded.summary))
                command = next(stage['argv'] for stage in sharded.stages if stage['name'] == 'ctest')
                self.assertNotIn('-R', command)

    def test_large_ctest_shard_arguments_and_names(self):
        for count in (1, 2):
            with self.subTest(count=count):
                names = tuple(f'test_large_ctest_shard_case_{i:04d}'
                              for i in range(max(2015, MADE_UP_ROWS) * count))
                # Equal timings alternate in name order. CTest numbers instead
                # follow registration order, including the excluded rows.
                registry = (names[-1], *SHARD_SLOW_FIXTURE_NAMES, *reversed(names[:-1]))
                driver = self.shard_driver('debug', shard=f'1/{count}')
                driver.cfg.shard_durations = {names[0]: ci_verify.Decimal(1)}
                driver.cfg.runner = Scripted(
                    driver.cfg.build_dir, ROOT, 'debug', ctest_shard_inventory=registry,
                    ctest_shard_labelled=SHARD_SLOW_FIXTURE_NAMES, junit_help='absent')
                calls = []

                def invoke(stage, argv, **kwargs):
                    self.assertLessEqual(max(map(len, argv)), 8000, stage)
                    calls.append(stage)
                    if stage == 'ctest-list-serial':
                        return self.discovery(())
                    return driver.cfg.runner(argv)

                driver.invoke = invoke
                driver.run_sharded_ctest(driver.cfg.build_dir, 1, self.discovery(registry),
                                         self.discovery(tuple(reversed(names))))
                self.assertEqual(calls, ['ctest-list-excluded', 'ctest-list-serial',
                                         'ctest-list-shard', 'ctest'])
                self.assertEqual(driver.failures, [])
                self.assertEqual(driver.summary['ctestRan'], list(names[::count]))

    def test_shard_discovery_and_execution_refuse_lost_or_duplicate_names(self):
        discovery = self.discovery(('a', 'b', 'c', 'd'))
        for bad_listing in (self.discovery(('a',)), self.discovery(('a', 'a'))):
            with self.subTest(listing=bad_listing.stdout):
                driver = self.shard_driver('release')
                driver.cfg.runner = mock.Mock(return_value=bad_listing)
                self.assertIsNone(driver.run_sharded_ctest(driver.cfg.build_dir, 1,
                                                          discovery, discovery))
                self.assertIn('ctest-shard-discovery', failure_stages(driver.summary))
                self.assertNotIn('ctest', stage_names(driver.summary))
        for output in (
                named_ctest_output(('c', 'c')),
                named_ctest_output(('c', 'outsider')),
                b'100% tests passed out of 2\n'):
            with self.subTest(output=output):
                driver = self.shard_driver('release')
                def runner(argv, **kwargs):
                    if '--help' in argv:
                        return Completed(0, b'CTest help\n')
                    return self.discovery(('c', 'd')) if '-N' in argv else Completed(0, output)
                driver.cfg.runner = runner
                driver.run_sharded_ctest(driver.cfg.build_dir, 1, discovery, discovery)
                self.assertIn('ctest-shard-accounting', failure_stages(driver.summary))

    def test_debug_build_label_discovery_refuses_hidden_or_overlapping_exclusions(self):
        registry = ('public_a', 'public_b', 'slow_a', 'slow_b')
        selection = self.discovery(('public_a', 'public_b'))
        for profile in ('debug', 'sanitizers'):
            for labelled in (('slow_a',), ('slow_a', 'slow_b', 'outsider'),
                             ('slow_a', 'slow_b', 'public_a')):
                with self.subTest(profile=profile, labelled=labelled):
                    driver = self.shard_driver(profile)
                    driver.cfg.runner = mock.Mock(return_value=self.discovery(labelled))
                    self.assertIsNone(driver.run_sharded_ctest(
                        driver.cfg.build_dir, 1, self.discovery(registry), selection))
                    self.assertIn('ctest-shard-discovery', failure_stages(driver.summary))
                    self.assertIn('registry minus labelled exclusions', driver.failures[-1]['error'])
                    self.assertNotIn('ctest', stage_names(driver.summary))

    def test_ctest_partition_is_exhaustive_disjoint_and_nonempty_for_every_count(self):
        names = tuple(f'public_{index:03}' for index in range(256))
        for count in range(1, 9):
            with self.subTest(count=count):
                parts = ci_verify.ctest_partitions(names, count)
                flat = [name for part in parts for name in part]
                self.assertEqual(sorted(flat), list(names))
                self.assertEqual(len(flat), len(set(flat)))
                self.assertEqual(len(parts), count)
                self.assertTrue(all(parts))
                self.assertEqual(ci_verify.ctest_partitions(tuple(reversed(names)), count),
                                 parts)
        # SHA-256("a"/"b"/"c"/"d") ends in bb/9d/c6/e4 respectively:
        # independent golden remainders modulo 4, in one-based shard order.
        self.assertEqual(ci_verify.ctest_partitions(tuple('dcba'), 4),
                         (('d',), ('b',), ('c',), ('a',)))
        self.assertEqual(ci_verify.ctest_partitions(tuple('dcba'), 1), (tuple('abcd'),))

    def test_ctest_partition_keeps_existing_owners_when_names_are_added(self):
        names = tuple(f'public_{index:03}' for index in range(256))
        for count in range(2, 9):
            before = ci_verify.ctest_partitions(names, count)
            after = ci_verify.ctest_partitions((*names, 'a_new_test', 'z_new_test'), count)
            for index, part in enumerate(before):
                self.assertTrue(set(part) <= set(after[index]), (count, index))

    def test_wall_estimate_balance_keeps_serial_off_longest_parallel_row(self):
        names = tuple('gfedcba')
        with tempfile.TemporaryDirectory() as temporary:
            table = Path(temporary) / 'durations.tsv'
            table.write_text('test\tseconds\na\t3\nb\t8\nc\t8\nd\t4\ne\t2\nf\t1\n')
            with mock.patch('builtins.print') as output:
                timed = self.shard_summaries(
                    4, profile='native', inventory=names, labelled=('a',),
                    extra=('--shard-durations', str(table)))
        # b wins the tie with c. Serial a joins g (median 3.5), while
        # e and f fit alongside d on two slots without extending its wall.
        # expectation corrected: 3 rows -> 2, 9.50 -> 6.50 and 3.167 -> 1.231,
        # because the shard totals now come from packing by estimated wall time.
        self.assertEqual([s['ctestRan'] for s in timed],
                         [['b'], ['c'], ['d', 'e', 'f'], ['a', 'g']])
        output.assert_any_call('ci_verify: shard 4/4: tests=2 seconds=6.50')
        output.assert_any_call('ci_verify: shard max/min=1.231', flush=True)
        self.assertIsNone(ci_verify.validate_ctest_shard_union(timed))

        plain = self.shard_summaries(4, profile='native', inventory=names, labelled=('a',))
        for index, summary in enumerate(plain):
            self.assertEqual(summary['ctestRan'], sorted(
                name for name in names if int(hashlib.sha256(name.encode()).hexdigest(), 16) % 4 == index))
        self.assertIsNone(ci_verify.validate_ctest_shard_union(plain))

    def test_timed_shards_cover_every_row_once(self):
        durations = {f'row_{i}': ci_verify.Decimal(i) for i in range(12)}
        names = (*durations, 'missing_parallel', 'missing_serial')
        serial = {'row_8', 'row_6', 'missing_serial'}
        with mock.patch('builtins.print'):
            for count in range(1, 9):
                parts = ci_verify.timed_ctest_partitions(names, count, durations, serial, jobs=4)
                self.assertEqual(len(parts), count)
                self.assertTrue(all(parts), parts)
                self.assertCountEqual([name for part in parts for name in part], names)

    def test_timed_shards_keep_serial_off_longest_parallel_row(self):
        seconds = {'P1': 100, 'P2': 1, 'P3': 1, 'S1': 50, 'S2': 40}
        serial = ('S1', 'S2')
        with tempfile.TemporaryDirectory() as temporary:
            table = Path(temporary) / 'durations.tsv'
            table.write_text('test\tseconds\n' + ''.join(
                f'{name}\t{value}\n' for name, value in seconds.items()))
            with mock.patch('builtins.print'):
                summaries = self.shard_summaries(
                    2, profile='native', inventory=tuple(seconds), labelled=serial,
                    extra=('--jobs', '32', '--shard-durations', str(table)))
        parts = [summary['ctestRan'] for summary in summaries]
        self.assertEqual(next(part for part in parts if 'P1' in part), ['P1'])
        # All three parallel rows fit on 32 slots. The old plan ran S2 after P1.
        walls = []
        for part in parts:
            longest = max((seconds[name] for name in part if name not in serial), default=0)
            walls.append(longest + sum(seconds[name] for name in part if name in serial))
        self.assertLessEqual(max(walls), seconds['P1'] + seconds['S2'])

    def test_timed_shards_are_repeatable_across_discovery_orders(self):
        names = tuple('abcdest')
        durations = dict(zip('abcst', map(ci_verify.Decimal, (10, 6, 6, 5, 4))))
        serial = {'s', 't'}
        # Three six-second rows fit below ten seconds on two slots, but four
        # do not. Even when a's shard becomes cheaper, t must stay off it.
        with mock.patch('builtins.print'):
            parts = ci_verify.timed_ctest_partitions(names, 2, durations, serial, jobs=2)
            self.assertEqual(parts, (('a', 'e'), ('b', 'c', 'd', 's', 't')))
            for order in (names[::-1], names):
                self.assertEqual(
                    ci_verify.timed_ctest_partitions(order, 2, durations, serial, jobs=2), parts)

    def test_timed_shards_require_serial_slice_for_all_run_serial_rows(self):
        # Driver.discover_ctest_shard lists -L '^serial-slice$' before packing.
        missing = set()
        for directory in ('tests', 'runner'):
            walk = _SerialLabelWalk()
            walk.walk_file(ROOT / directory / 'CMakeLists.txt')
            missing.update(walk.serial - walk.labelled)
        if missing:
            self.fail('RUN_SERIAL without serial-slice: ' + ', '.join(sorted(missing)))

    def test_ctest_partition_refuses_duplicate_names_empty_rows_and_empty_shards(self):
        for names, count in ((('a', 'a'), 1), ((), 1), (('a',), 2)):
            with self.subTest(names=names, count=count):
                with self.assertRaises(ValueError):
                    ci_verify.ctest_partitions(names, count)
        # Hash assignment can leave an empty shard even when len(names) >= N.
        with self.assertRaisesRegex(ValueError, 'zero rows'):
            ci_verify.ctest_partitions(('a', 'b'), 2)
        for index, count in ((0, 4), (5, 4), (1, 0), (1, 9), (True, 2), (1, 2.0)):
            with self.subTest(index=index, count=count):
                with self.assertRaises(ConfigError):
                    ci_verify.CTestShard(index, count)

    def test_ctest_registry_hash_uses_sorted_utf8_names_with_final_newlines(self):
        # U+E000 precedes U+10000 in UTF-8 byte order but follows it in
        # JavaScript's default UTF-16 sort. The lab deliberately sorts bytes.
        names = ('\U00010000', 'beta', '\ue000', 'alpha', 'é')
        wire = b'alpha\nbeta\n\xc3\xa9\n\xee\x80\x80\n\xf0\x90\x80\x80\n'
        expected = hashlib.sha256(wire).hexdigest()
        self.assertEqual(ci_verify.ctest_registry_sha256(names), expected)
        self.assertEqual(ci_verify.ctest_registry_sha256(tuple(reversed(names))), expected)
        self.assertNotEqual(expected, hashlib.sha256(wire[:-1]).hexdigest())
        self.assertNotEqual(ci_verify.ctest_registry_sha256(('alpha', 'gamma')), expected)
        for listing in (b'Test #1: a\nTest #2: a\nTotal Tests: 2\n',
                        b'Test #1: a\nTest #1: b\nTotal Tests: 2\n',
                        b'Test #1: a\nTotal Tests: 2\n', b'Total Tests: 0\n',
                        b'Test #1: \xff\nTotal Tests: 1\n'):
            with self.subTest(listing=listing):
                with self.assertRaises(ValueError):
                    ci_verify.ctest_registry(listing)

    def test_ctest_shard_evidence_requires_actual_names_and_consistent_categories(self):
        names = ('pass', 'skip', 'missing', 'disabled')
        output = named_ctest_output(names, skipped=('skip',), not_run=('missing',),
                                    disabled=('disabled',))
        self.assertEqual(ci_verify.ctest_shard_evidence(output, names),
                         {'ran': ['pass'], 'skipped': ['skip'],
                          'notRun': ['missing'], 'disabled': ['disabled']})
        good = named_ctest_output(('a', 'b'))
        for corrupted in (
                good.replace(b'2/2 Test #2: b ........Passed 0.01 sec\n', b''),
                good.replace(b'2/2 Test #2: b', b'2/2 Test #2: a'),
                good.replace(b'2/2 Test #2: b', b'2/2 Test #2: outsider'),
                good.replace(b'out of 2', b'out of 3'),
                b'No tests were found!!!\n'):
            with self.subTest(output=corrupted):
                with self.assertRaises(ValueError):
                    ci_verify.ctest_shard_evidence(corrupted, ('a', 'b'))
        with self.assertRaises(ValueError):
            ci_verify.ctest_shard_evidence(
                output.replace(b' - skip (Skipped)', b' - pass (Skipped)'), names)
        with self.assertRaises(ValueError):
            ci_verify.ctest_shard_evidence(
                b'1/1 Test #1: \xff ........Passed 0.01 sec\n\n'
                b'100% tests passed out of 1\n', ('\ufffd',))

    def shard_summaries(self, count, *, profile='debug', overlay=False, extra=(),
                        inventory=None, labelled=SHARD_SLOW_FIXTURE_NAMES, fresh=False, **exits):
        """Produce original JSON through main -> Driver.run -> write_summary.

        Only external commands are scripted. Never hand-assemble a passed
        stage table or an expected registry digest. Cache originals within a
        test; mutations receive independent JSON copies, and partition
        mutations explicitly request fresh Driver runs.
        """
        key = (count, profile, overlay, tuple(extra), inventory, labelled, tuple(sorted(exits.items())))
        cache = self.__dict__.setdefault('_shard_summaries_cache', {})
        if not fresh and key in cache:
            return json.loads(cache[key])
        pinned = ()
        if inventory is None:
            floors = LAB_SHARD_FLOORS.get(profile)
            public = MADE_UP_ROWS if profile in ('debug', 'sanitizers') else 256
            if floors is not None:
                public = floors[False]
            pin_count = 0 if floors is None else floors[True] - floors[False]
            pinned = tuple(sorted(ci_verify.private_fixture_rows(ROOT))[:pin_count])
            self.assertEqual(len(pinned), pin_count)
            inventory = (*pinned, *(f'public_{row:03}' for row in range(public)), *labelled)
        commands = {name: 0 for name in LAB_SHARD_GUARDS}
        commands.update(exits)
        skipped = commands.pop('ctest_skipped', () if overlay else pinned)
        summaries = []
        with mock.patch.dict(os.environ, {'PINEFORGE_PRIVATE_FIXTURES':
                                         '1' if overlay else ''}):
            for index in range(1, count + 1):
                temporary = tempfile.TemporaryDirectory(prefix='ci-shard-summary-')
                self.addCleanup(temporary.cleanup)
                build_dir = Path(temporary.name) / 'build'
                scripted = Scripted(
                    build_dir, ROOT, profile,
                    ctest_shard_inventory=inventory, ctest_skipped=skipped,
                    ctest_shard_labelled=labelled, junit_help='absent', **commands)
                code = run_driver(
                    profile, build_dir, scripted,
                    extra=['--ctest-shard', f'{index}/{count}', *extra])
                self.assertEqual(code, 0, f'{profile} shard {index}/{count} was refused or failed')
                summary = load_summary(build_dir)
                self.assertEqual(code, 0, summary['failures'])
                self.assertEqual(summary['profile'], profile)
                self.assertEqual(summary['status'], 'passed')
                self.assertEqual(summary['failures'], [])
                self.assertIs(summary['ctestPrivateFixturesOverlay'], overlay)
                self.assertEqual(summary['ctestRegisteredNames'], sorted(inventory))
                self.assertEqual(summary['ctestRegistered'], len(inventory))
                summaries.append(summary)
        if not fresh:
            cache[key] = json.dumps(summaries)
        return summaries

    @staticmethod
    def native_live_inventory():
        required = {
            'native_live_help', 'test_live_json', 'test_native_live_startup',
            'test_native_live_store', 'test_native_live_routing',
            'test_native_example_batch', 'test_native_example_selected',
            'test_native_live_equivalence_split',
        }
        if (ROOT / 'runner' / 'transport.cpp').is_file():
            required.add('test_native_live_websocket')
        required.update(path.stem for path in (ROOT / 'tests').glob('native_live*_e2e.py'))
        required.remove('native_live_equivalence_e2e')
        probes = driver_probes((ROOT / 'tests' / 'native_live_equivalence_e2e.py').read_text())
        required.update('native_live_equivalence_e2e_' + probe for probe in probes)
        # 86 - 1 parent + 8 probe rows + 1 cover row = 94; keep the synthetic rows.
        return (*sorted(required),
                *(f'runner_synthetic_{index:03}' for index in range(94 - len(required))))

    def test_native_live_inventory_requires_probe_rows_and_split_cover(self):
        inventory = self.native_live_inventory()
        probes = driver_probes((ROOT / 'tests' / 'native_live_equivalence_e2e.py').read_text())
        required = {'test_native_live_equivalence_split',
                    *('native_live_equivalence_e2e_' + probe for probe in probes)}
        self.assertEqual(required - set(inventory), set())
        self.assertNotIn('native_live_equivalence_e2e', inventory)
        self.assertEqual(len(inventory), 94)
        self.assertEqual(len(inventory), len(set(inventory)))

    def test_native_live_shards_cover_94_rows_and_use_the_profile_test_directory(self):
        inventory = self.native_live_inventory()
        self.assertEqual(len(inventory), 94)
        for profile in ('native', 'live-sanitizers', 'live-tsan'):
            with self.subTest(profile=profile):
                extra = (('--require-websocket',) if profile == 'native'
                         and (ROOT / 'runner' / 'transport.cpp').is_file() else ())
                summaries = self.shard_summaries(
                    4, profile=profile, inventory=inventory, labelled=(), extra=extra)
                flat = []
                for index, summary in enumerate(summaries, 1):
                    expected = sorted(name for name in inventory if
                                      int(hashlib.sha256(name.encode()).hexdigest(), 16) % 4
                                      == index - 1)
                    self.assertEqual(summary['ctestRan'], expected)
                    self.assertEqual(summary['ctestRegisteredNames'], sorted(inventory))
                    self.assertEqual(summary['ctestUnshardedSelectedNames'], sorted(inventory))
                    self.assertEqual(summary['ctestExcludedNames'], [])
                    self.assertIsNone(summary['excludeLabel'])
                    self.assertEqual(summary['ctestSelected'], len(expected))
                    flat.extend(summary['ctestRan'])
                    test_dir = Path(summary['buildDir'])
                    if profile != 'native':
                        test_dir /= 'runner'
                    for stage in summary['stages']:
                        argv = stage.get('argv', [])
                        if argv and argv[0] == 'setarch':
                            self.assertEqual(argv[2], '-R')
                            argv = argv[3:]
                        if argv and argv[0] == 'ctest' and '--test-dir' in argv:
                            self.assertEqual(argv[argv.index('--test-dir') + 1], str(test_dir))
                            self.assertNotIn('-LE', argv)
                            self.assertNotIn('-L', argv)
                self.assertEqual(sorted(flat), sorted(inventory))
                self.assertEqual(len(flat), len(set(flat)))
                self.assertIsNone(ci_verify.validate_ctest_shard_union(summaries))
                lost = json.loads(json.dumps(summaries))
                omitted = lost[0]['ctestRan'].pop()
                for key in ('ctestSelected', 'ctestRows', 'ctestTotal'):
                    lost[0][key] -= 1
                # Selected-build accounting refuses the unchanged plan first.
                expected_error = (
                    'selected build targets/inputs differ from shard execution'
                    if profile != 'native' else 'CTest shard union lost or added a row')
                with self.assertRaises(ValueError) as refusal:
                    ci_verify.validate_ctest_shard_union(lost)
                self.assertEqual(str(refusal.exception), expected_error)
                if profile != 'native':
                    # Independently omit the same row from results and both
                    # selections. Keep the producer map, archives, install/build
                    # targets, argv and stage proofs: extra build targets are
                    # allowed, so only the global union refusal applies.
                    lost_from_plan = json.loads(json.dumps(summaries))
                    lost_from_plan[0]['ctestRan'].remove(omitted)
                    for key in ('ctestSelected', 'ctestRows', 'ctestTotal'):
                        lost_from_plan[0][key] -= 1
                    for key in ('ctestBuildInventory', 'ctestBuildInventoryAfter'):
                        lost_from_plan[0][key]['selectedNames'].remove(omitted)
                    with self.assertRaises(ValueError) as refusal:
                        ci_verify.validate_ctest_shard_union(lost_from_plan)
                    self.assertEqual(str(refusal.exception), 'CTest shard union lost or added a row')

    def test_native_live_shard_result_accounting_refuses_one_lost_row(self):
        inventory = self.native_live_inventory()
        for profile in ('native', 'live-sanitizers', 'live-tsan'):
            with self.subTest(profile=profile):
                driver = self.shard_driver(profile, shard='2/4')

                def runner(argv, **kwargs):
                    if argv[0] == 'setarch':
                        self.assertEqual(argv[2], '-R')
                        argv = argv[3:]
                    if '--help' in argv:
                        return Completed(0, b'CTest help\n')
                    if '-N' in argv:
                        return self.discovery(inventory)
                    names = ctest_index_selection(argv, inventory)
                    self.assertGreater(len(names), 1)
                    return Completed(0, named_ctest_output(names[:-1]))

                driver.cfg.runner = runner
                test_dir = driver.cfg.build_dir
                if profile != 'native':
                    test_dir /= 'runner'
                driver.run_sharded_ctest(
                    test_dir, 1, self.discovery(inventory), self.discovery(inventory))
                self.assertEqual(failure_stages(driver.summary), ['ctest-shard-accounting'])
                self.assertIn('result names differ from the selected shard (lost or extra row)',
                              driver.failures[0]['error'])

    def test_native_live_one_of_one_union_accepts_original_driver_summaries(self):
        for profile in ('native', 'live-sanitizers', 'live-tsan'):
            with self.subTest(profile=profile):
                summaries = self.shard_summaries(
                    1, profile=profile, inventory=self.native_live_inventory(), labelled=())
                self.assertIsNone(ci_verify.validate_ctest_shard_union(summaries))

    def test_native_live_union_requires_local_proofs_and_shard_one_shared_proofs(self):
        inventory = self.native_live_inventory()
        for profile in ('native', 'live-sanitizers', 'live-tsan'):
            with self.subTest(profile=profile):
                extra = (('--require-websocket',) if profile == 'native'
                         and (ROOT / 'runner' / 'transport.cpp').is_file() else ())
                baseline = self.shard_summaries(
                    4, profile=profile, inventory=inventory, labelled=(), extra=extra)
                local = LAB_SHARD_EVERY | {'examples-assert-live'}
                shared = LAB_SHARD_GUARDS | {'native-help'}
                if baseline[0]['requireWebsocket']:
                    shared |= {'require-websocket'}
                if profile == 'native':
                    local |= LAB_SHARD_ABI
                    shared |= {'native-include-independence'}
                else:
                    local |= {'abi-providers-skipped', 'live-test-inventory',
                              'live-test-inventory-required'}
                if profile == 'live-sanitizers':
                    local |= {'sanitizer-public-flag', 'live-sanitizer-coverage'}
                if profile == 'live-tsan':
                    local |= {'runner-thread-sanitizer-coverage'}
                self.assertEqual(ci_verify.ctest_every_stages(profile), local)
                self.assertEqual(ci_verify.ctest_shared_stages(
                    profile, baseline[0]['requireWebsocket']), shared)
                for index, summary in enumerate(baseline, 1):
                    stages = {stage['name']: stage for stage in summary['stages']}
                    for name in local:
                        self.assertEqual((stages[name]['status'], stages[name]['exitCode']),
                                         ('passed', 0), (index, name))
                    for name in shared:
                        self.assertEqual(stages[name]['status'],
                                         'passed' if index == 1 else 'deferred', (index, name))
                    self.assertEqual({stage['name'] for stage in summary['stages']
                                      if stage['status'] == 'deferred'},
                                     shared if index != 1 else set())
                self.assertIsNone(ci_verify.validate_ctest_shard_union(baseline))
                # Both runner-only builds must prove each local build step,
                # even on a shard without the shared install and WebSocket gates.
                if profile != 'native':
                    local |= {'ctest-build-list', 'ctest-build-inventory', 'ctest-build-mapping',
                              'ctest-build-list-after', 'ctest-build-inventory-after',
                              'ctest-build-coverage', 'ctest-build-accounting'}
                for name in sorted(local | shared):
                    changed = json.loads(json.dumps(baseline))
                    position = 1 if name in local else 0
                    changed[position]['stages'] = [
                        stage for stage in changed[position]['stages'] if stage['name'] != name]
                    with self.subTest(missing=name), self.assertRaisesRegex(
                            ValueError, 'did not prove required stage|no successful shard 1 proof'):
                        ci_verify.validate_ctest_shard_union(changed)
                changed = json.loads(json.dumps(baseline))
                native_help = next(stage for stage in changed[1]['stages']
                                   if stage['name'] == 'native-help')
                native_help.update(status='passed', exitCode=0)
                with self.assertRaisesRegex(ValueError, 'shared stage must defer'):
                    ci_verify.validate_ctest_shard_union(changed)
                if profile != 'native':
                    changed = json.loads(json.dumps(baseline))
                    changed[1]['requireWebsocket'] = int(changed[1]['requireWebsocket'])
                    with self.assertRaisesRegex(
                            ValueError, 'failed shard or mismatched CTest registry hash/configuration'):
                        ci_verify.validate_ctest_shard_union(changed)

    def test_live_only_shard_floors_remain_undivided_with_or_without_transport(self):
        original_is_file = Path.is_file
        for present in (False, True):
            def is_file(path):
                if path == ROOT / 'runner' / 'transport.cpp':
                    return present
                return original_is_file(path)
            with mock.patch.object(Path, 'is_file', autospec=True, side_effect=is_file):
                for profile in ('live-sanitizers', 'live-tsan'):
                    with self.subTest(profile=profile, transport=present):
                        floor = 21 if present else 20
                        driver = self.shard_driver(profile, shard='2/4')
                        self.assertEqual(driver.summary['minTests'], floor)
                        with self.assertRaisesRegex(ConfigError, 'undivided profile floor'):
                            self.shard_driver(profile, shard='2/4',
                                              extra=('--min-tests', str(floor - 1)))
                        registry = tuple(f'capacity_{index}' for index in range(floor - 1))
                        driver.enforce_sharded_test_floor(
                            Completed(0, named_ctest_output(registry[:1])),
                            registry, registry, registry[:1])
                        self.assertEqual(failure_stages(driver.summary), ['ctest-floor'])
                        self.assertIn(f'below the floor of {floor}', driver.failures[0]['error'])
                        summaries = self.shard_summaries(
                            4, profile=profile, inventory=self.native_live_inventory(), labelled=())
                        self.assertIsNone(ci_verify.validate_ctest_shard_union(summaries))
                        for summary in summaries:
                            self.assertEqual(summary['minTests'], floor)
                            summary['minTests'] = floor // 4
                        with self.assertRaisesRegex(ValueError, 'lowered the registration floor'):
                            ci_verify.validate_ctest_shard_union(summaries)

    def test_live_only_union_requires_skip_proofs_and_the_global_execution_floor(self):
        original = self.native_live_inventory()
        pinned = next(name for name in sorted(ci_verify.private_fixture_rows(ROOT))
                      if name not in original)
        inventory = (*original[:-1], pinned)
        for profile in ('live-sanitizers', 'live-tsan'):
            with self.subTest(profile=profile):
                baseline = self.shard_summaries(
                    4, profile=profile, inventory=inventory, labelled=(), ctest_skipped=(pinned,))
                self.assertIsNone(ci_verify.validate_ctest_shard_union(baseline))
                self.assertEqual(sum(summary['ctestRows'] for summary in baseline), 93)
                changed = json.loads(json.dumps(baseline))
                skipped = next(summary for summary in changed if summary['ctestSkipped'])
                skipped['stages'] = [stage for stage in skipped['stages']
                                     if stage['name'] != 'live-test-skips']
                with self.assertRaisesRegex(
                        ValueError, 'did not prove required stage live-test-skips'):
                    ci_verify.validate_ctest_shard_union(changed)
                changed = json.loads(json.dumps(baseline))
                for summary in changed:
                    summary['minTests'] = 94
                with self.assertRaisesRegex(ValueError, 'unchanged global floor'):
                    ci_verify.validate_ctest_shard_union(changed)

    def test_live_only_union_cannot_lower_the_floor_or_credit_a_websocket_skip(self):
        original = self.native_live_inventory()
        websocket = 'test_native_live_websocket'
        self.assertIn(websocket, original)
        pinned = next(name for name in sorted(ci_verify.private_fixture_rows(ROOT))
                      if name not in original)
        inventory = (*original[:-1], pinned)
        for profile in ('live-sanitizers', 'live-tsan'):
            with self.subTest(profile=profile):
                baseline = self.shard_summaries(
                    1, profile=profile, inventory=inventory, labelled=(), ctest_skipped=(pinned,))
                self.assertIsNone(ci_verify.validate_ctest_shard_union(baseline))
                changed = json.loads(json.dumps(baseline))
                changed[0]['requireWebsocket'] = 1
                with self.assertRaisesRegex(ValueError, 'WebSocket requirement must be a boolean'):
                    ci_verify.validate_ctest_shard_union(changed)
                changed = json.loads(json.dumps(baseline))
                changed[0]['requireWebsocket'] = False
                changed[0]['minTests'] = LIVE_SANITIZERS_MIN_TESTS - 1
                with self.assertRaisesRegex(ValueError, 'lowered the registration floor'):
                    ci_verify.validate_ctest_shard_union(changed)
                changed = json.loads(json.dumps(baseline))
                changed[0]['ctestRan'].remove(websocket)
                changed[0]['ctestRan'].append(pinned)
                changed[0]['ctestRan'].sort()
                changed[0]['ctestSkipped'] = [websocket]
                changed[0]['minTests'] = 94
                with self.assertRaisesRegex(ValueError, 'unchanged global floor'):
                    ci_verify.validate_ctest_shard_union(changed)

    def assert_lab_shard_contract(self, summaries):
        """Lab b53dba5e44 recipes.mjs/shards.mjs literals over producer output."""
        reference = summaries[0]
        profile = reference['profile']
        overlay = reference['ctestPrivateFixturesOverlay']
        every = LAB_SHARD_EVERY | (
            {'abi-providers-skipped'} if profile == 'kernel' else LAB_SHARD_ABI)
        first = set(LAB_SHARD_GUARDS)
        if profile in ('release', 'kernel'):
            every |= {'examples-assert-live'}
            first.add('native-include-independence')
        if profile == 'release':
            first.update(LAB_RELEASE_PACKAGE)
        if profile == 'kernel':
            first.update(('kernel-residuals', 'native-help'))
        if profile == 'sanitizers':
            every |= {'sanitizer-public-flag'}
        floor = LAB_SHARD_FLOORS.get(profile, {}).get(overlay)
        registry = reference['ctestRegisteredNames']
        excluded = sorted(SHARD_SLOW_FIXTURE_NAMES) if LAB_SHARD_EXCLUDE[profile] else []
        selection = sorted(set(registry) - set(excluded))
        digest = hashlib.sha256(b''.join(
            name.encode('utf-8') + b'\n' for name in sorted(registry, key=lambda n: n.encode('utf-8'))
        )).hexdigest()
        union = []
        for index, summary in enumerate(summaries, 1):
            self.assertEqual(summary['ctestShard'], {'index': index, 'count': len(summaries)})
            self.assertEqual(summary['excludeLabel'], LAB_SHARD_EXCLUDE[profile])
            self.assertEqual(summary['minTests'], floor)
            self.assertIs(type(summary['ctestPrivateFixturesOverlay']), bool)
            self.assertEqual(summary['ctestPrivateFixturesOverlay'], overlay)
            self.assertEqual(summary['ctestRegisteredNames'], sorted(registry))
            self.assertEqual(summary['ctestRegistered'], len(registry))
            self.assertEqual(summary['ctestRegistrySha256'], digest)
            self.assertEqual(summary['ctestExcludedNames'], excluded)
            self.assertEqual(summary['ctestUnshardedSelectedNames'], selection)
            self.assertEqual(summary['ctestUnshardedSelected'], len(selection))
            self.assertTrue(set(excluded).isdisjoint(summary['ctestUnshardedSelectedNames']))
            self.assertEqual(sorted(excluded + summary['ctestUnshardedSelectedNames']),
                             sorted(registry))
            for field in ('ctestRan', 'ctestSkipped', 'ctestNotRun', 'ctestDisabled'):
                self.assertIsInstance(summary[field], list, field)
                self.assertTrue(all(isinstance(n, str) and n for n in summary[field]), field)
            self.assertEqual(summary['ctestNotRun'], [])
            self.assertEqual(summary['ctestDisabled'], [])
            rows = summary['ctestRan'] + summary['ctestSkipped']
            self.assertTrue(rows)
            self.assertTrue(set(rows) <= set(selection))
            self.assertEqual(summary['ctestSelected'], len(rows))
            self.assertEqual(summary['ctestRows'], len(summary['ctestRan']))
            self.assertEqual(summary['ctestTotal'], len(rows))
            for key in ('ctestRegistered', 'ctestUnshardedSelected', 'ctestSelected',
                        'ctestRows', 'ctestTotal'):
                self.assertIs(type(summary[key]), int, key)
            union.extend(rows)
            stages = {stage['name']: stage for stage in summary['stages']}
            self.assertEqual(len(stages), len(summary['stages']))
            for name in every:
                self.assertEqual((stages[name]['status'], stages[name]['exitCode']),
                                 ('passed', 0), (index, name))
                self.assertIs(type(stages[name]['exitCode']), int, name)
            for name in first:
                stage = stages[name]
                if index == 1:
                    self.assertEqual((stage['status'], stage['exitCode']), ('passed', 0), name)
                else:
                    self.assertEqual(stage['status'], 'deferred', name)
                    self.assertEqual(stage['ownerShard'], 1, name)
                    self.assertIs(type(stage['ownerShard']), int, name)
                    self.assertIsNone(stage['exitCode'], name)
            self.assertEqual({stage['name'] for stage in summary['stages']
                              if stage['status'] == 'deferred'},
                             first if index != 1 else set())
            ctest_log = Path(summary['buildDir']) / 'ci-logs/ctest.log'
            text = ctest_log.read_text()
            self.assertRegex(text, r'100% tests passed(?:, 0 tests failed)? out of \d+')
            self.assertEqual(int(re.findall(r'out of (\d+)', text)[-1]), summary['ctestTotal'])
        self.assertEqual(sorted(union), selection)
        self.assertEqual(len(union), len(set(union)))
        if floor is not None:
            self.assertGreaterEqual(sum(len(s['ctestRan']) for s in summaries), floor)

    def test_ctest_union_accepts_every_count_and_refuses_a_lost_or_duplicated_row(self):
        for count in range(1, 9):
            with self.subTest(count=count):
                summaries = self.shard_summaries(count)
                self.assert_lab_shard_contract(summaries)
                self.assertIsNone(ci_verify.validate_ctest_shard_union(summaries))
        partition = ci_verify.ctest_partitions

        def drops_one(names, count):
            parts = [list(part) for part in partition(names, count)]
            parts[0].pop()
            return tuple(tuple(part) for part in parts)

        with mock.patch.object(ci_verify, 'ctest_partitions', side_effect=drops_one):
            lost = self.shard_summaries(4, fresh=True)
        with self.assertRaisesRegex(ValueError, 'lost or added'):
            ci_verify.validate_ctest_shard_union(lost)

        def duplicates_one(names, count):
            parts = [list(part) for part in partition(names, count)]
            parts[1].append(parts[0][0])
            return tuple(tuple(part) for part in parts)

        with mock.patch.object(ci_verify, 'ctest_partitions', side_effect=duplicates_one):
            duplicated = self.shard_summaries(4, fresh=True)
        with self.assertRaisesRegex(ValueError, 'duplicated CTest row'):
            ci_verify.validate_ctest_shard_union(duplicated)
        within = self.shard_summaries(4)
        within[0]['ctestRan'].append(within[0]['ctestRan'][0])
        with self.assertRaisesRegex(ValueError, 'duplicated CTest row'):
            ci_verify.validate_ctest_shard_union(within)

    def test_real_summaries_match_lab_stages_and_floors_in_both_fixture_worlds(self):
        # The sharded private leg (release with the overlay) is not a case: no recipe shards it; test_green_overlay_present_all_private_rows_run and test_kernel_and_release_carry_a_row_floor_and_the_others_do_not hold it unsharded.
        for profile, overlay in (('release', False), ('debug', False), ('debug', True),
                                 ('sanitizers', False), ('sanitizers', True),
                                 ('kernel', False), ('kernel', True)):
            with self.subTest(profile=profile, overlay=overlay):
                summaries = self.shard_summaries(2, profile=profile, overlay=overlay)
                self.assert_lab_shard_contract(summaries)
                self.assertIsNone(ci_verify.validate_ctest_shard_union(summaries))

    def test_private_union_requires_the_private_checks_on_every_shard(self):
        summaries = self.shard_summaries(2, profile='native', overlay=True, labelled=())
        for name in ('private-fixture-paths', 'ctest-private-fixtures'):
            with self.subTest(missing=name):
                changed = json.loads(json.dumps(summaries))
                changed[1]['stages'] = [s for s in changed[1]['stages'] if s['name'] != name]
                with self.assertRaisesRegex(ValueError, 'required stage ' + name):
                    ci_verify.validate_ctest_shard_union(changed)
        changed = json.loads(json.dumps(summaries))
        row = changed[1]['ctestRan'].pop()
        changed[1]['ctestRows'] -= 1
        changed[1]['ctestSkipped'].append(row)
        with self.assertRaisesRegex(ValueError, re.escape(row)):
            ci_verify.validate_ctest_shard_union(changed)

    def test_debug_exclusion_refuses_unpinned_slow_rows(self):
        # Red-first expectation on c1d10e15e3: extra labels still clear every count.
        # Also replace a known label with the outsider: equal counts must fail.
        outsider = 'test_unpinned_slow_regression'
        commands = {name: 0 for name in LAB_SHARD_GUARDS}
        for profile in ('debug', 'sanitizers'):
            for shard in (None, '1/1', '1/4'):
                for labelled in ((*SHARD_SLOW_FIXTURE_NAMES, outsider),
                                 (SHARD_SLOW_FIXTURE_NAMES[0], outsider)):
                    with self.subTest(profile=profile, shard=shard, labelled=labelled):
                        inventory = (*(f'public_slow_bound_{row}' for row in range(MADE_UP_ROWS)),
                                     *SHARD_SLOW_FIXTURE_NAMES, outsider)
                        code, summary, _, _ = DriverOrderingAndAggregation.run_profile(
                            self, profile,
                            extra=[] if shard is None else ['--ctest-shard', shard],
                            ctest_shard_inventory=inventory, ctest_shard_labelled=labelled,
                            junit_help='absent', **commands)
                        self.assertEqual(code, 1)
                        stage = ('ctest-shard-discovery' if shard == '1/4'
                                 else 'ctest-exclusion')
                        self.assertEqual(failure_stages(summary), [stage])
                        self.assertIn(outsider, summary['failures'][0]['error'])
                        self.assertIn('unpinned slow rows', summary['failures'][0]['error'])

    def test_slow_exclusion_accepts_conditionally_registered_subset(self):
        # Only two source-pinned names register here. Equality with the full
        # policy set would refuse this valid conditional registry.
        commands = {name: 0 for name in LAB_SHARD_GUARDS}
        inventory = (*(f'public_slow_bound_{row}' for row in range(MADE_UP_ROWS)),
                     *SHARD_SLOW_FIXTURE_NAMES)
        for profile in ('debug', 'sanitizers'):
            for shard in (None, '1/1', '1/4'):
                with self.subTest(profile=profile, shard=shard):
                    code, summary, _, _ = DriverOrderingAndAggregation.run_profile(
                        self, profile,
                        extra=[] if shard is None else ['--ctest-shard', shard],
                        ctest_shard_inventory=inventory,
                        ctest_shard_labelled=SHARD_SLOW_FIXTURE_NAMES,
                        junit_help='absent', **commands)
                    self.assertEqual(code, 0, summary['failures'])
                    self.assertEqual(summary['status'], 'passed')

    def test_debug_sharded_absent_world_accepts_pinned_skips(self):
        # Dropping `self.cfg.exclude_label or` at the pinned-row condition
        # leaves floorless Debug shards with no pins and turns this red.
        pinned = tuple(sorted(ci_verify.private_fixture_rows(ROOT)
                              - frozenset(SHARD_SLOW_FIXTURE_NAMES)))
        self.assertTrue(pinned)
        outsider = 'public_unpinned_skip'
        inventory = (*pinned, outsider, *(f'public_skip_{row}' for row in range(MADE_UP_ROWS)),
                     *SHARD_SLOW_FIXTURE_NAMES)
        commands = {name: 0 for name in LAB_SHARD_GUARDS}
        for profile in ('debug', 'sanitizers'):
            with self.subTest(profile=profile), mock.patch.dict(
                    os.environ, {'PINEFORGE_PRIVATE_FIXTURES': ''}):
                summaries = self.shard_summaries(
                    4, profile=profile, inventory=inventory, ctest_skipped=pinned)
                self.assert_lab_shard_contract(summaries)
                self.assertIsNone(ci_verify.validate_ctest_shard_union(summaries))
                self.assertEqual(sorted(name for summary in summaries
                                        for name in summary['ctestSkipped']), sorted(pinned))
                for summary in summaries:
                    self.assertIsNone(summary['minTests'])
                    self.assertEqual(summary['status'], 'passed')
                    self.assertIn('ctest-floor', stage_names(summary))
                # Independently choose the shard observing one additional skip.
                owner = int(hashlib.sha256(outsider.encode('utf-8')).hexdigest(), 16) % 4 + 1
                code, bad, _, _ = DriverOrderingAndAggregation.run_profile(
                    self, profile, extra=['--ctest-shard', f'{owner}/4'],
                    ctest_shard_inventory=inventory,
                    ctest_shard_labelled=SHARD_SLOW_FIXTURE_NAMES,
                    ctest_skipped=(*pinned, outsider), junit_help='absent', **commands)
                self.assertEqual(code, 1)
                self.assertEqual(failure_stages(bad), ['ctest-floor'])
                self.assertIn(outsider, bad['failures'][0]['error'])
                self.assertIn('unpermitted skips', bad['failures'][0]['error'])

    def test_debug_builds_declare_all_labelled_names_and_partition_only_selected_names(self):
        labelled = SHARD_SLOW_FIXTURE_NAMES
        partition = ci_verify.ctest_partitions
        for profile in ('debug', 'sanitizers'):
            for count in (1, 2, 4):
                with self.subTest(profile=profile, count=count):
                    with mock.patch.object(ci_verify, 'ctest_partitions', wraps=partition) as calls:
                        summaries = self.shard_summaries(
                            count, profile=profile, labelled=labelled, fresh=True)
                    self.assert_lab_shard_contract(summaries)
                    registry = set(summaries[0]['ctestRegisteredNames'])
                    selected = registry - set(labelled)
                    self.assertEqual(len(calls.call_args_list), count)
                    for call in calls.call_args_list:
                        self.assertEqual(set(call.args[0]), selected)
                        self.assertEqual(call.args[1], count)
                    for summary in summaries:
                        self.assertEqual(summary['ctestExcludedNames'], sorted(labelled))
                        listing = next(stage for stage in summary['stages']
                                       if stage['name'] == 'ctest-list-excluded')
                        self.assertEqual(listing['argv'][-3:], ['-N', '-L', 'slow'])
                        text = (Path(summary['buildDir']) / listing['log']).read_text()
                        listed = re.findall(r'^Test #\d+: (.+)$', text, re.MULTILINE)
                        self.assertEqual(sorted(listed), sorted(labelled))
                        for field in ('ctestRan', 'ctestSkipped', 'ctestNotRun', 'ctestDisabled'):
                            self.assertTrue(set(summary[field]).isdisjoint(labelled), field)
                    self.assertIsNone(ci_verify.validate_ctest_shard_union(summaries))

    def test_release_and_kernel_run_the_labelled_rows_by_default(self):
        for profile in ('release', 'kernel'):
            with self.subTest(profile=profile):
                summaries = self.shard_summaries(2, profile=profile)
                self.assert_lab_shard_contract(summaries)
                ran = [name for summary in summaries for name in summary['ctestRan']]
                self.assertTrue(set(SHARD_SLOW_FIXTURE_NAMES) <= set(ran))
                for summary in summaries:
                    self.assertIsNone(summary['excludeLabel'])
                    self.assertEqual(summary['ctestExcludedNames'], [])
                    self.assertNotIn('ctest-list-excluded', stage_names(summary))
                    command = next(stage['argv'] for stage in summary['stages']
                                   if stage['name'] == 'ctest')
                    self.assertNotIn('-LE', command)

    def test_native_runs_the_labelled_rows_by_default(self):
        inventory = (*(f'public_{row}' for row in range(1024)), *SHARD_SLOW_FIXTURE_NAMES)
        commands = {name: 0 for name in LAB_SHARD_GUARDS}
        code, summary, _, _ = DriverOrderingAndAggregation.run_profile(
            self, 'native', ctest_shard_inventory=inventory,
            ctest_shard_labelled=SHARD_SLOW_FIXTURE_NAMES, junit_help='absent', **commands)
        self.assertEqual(code, 0, summary['failures'])
        self.assertIsNone(summary['excludeLabel'])
        self.assertEqual(summary['ctestRegistered'], len(inventory))
        self.assertEqual(summary['ctestSelected'], len(inventory))
        self.assertEqual(summary['ctestRows'], len(inventory))
        ctest = next(stage for stage in summary['stages'] if stage['name'] == 'ctest')
        self.assertNotIn('-LE', ctest['argv'])
        text = (Path(summary['buildDir']) / ctest['log']).read_text()
        ran = re.findall(r'Test #\d+: (.+?) \.+Passed', text)
        self.assertEqual(sorted(ran), sorted(inventory))
        self.assertTrue(set(SHARD_SLOW_FIXTURE_NAMES) <= set(ran))

    def test_explicit_release_exclusion_still_uses_unsharded_accounting(self):
        labelled = SHARD_SLOW_FIXTURE_NAMES
        inventory = (*(f'public_{row}' for row in range(MADE_UP_ROWS)), *labelled)
        commands = {name: 0 for name in LAB_SHARD_GUARDS}
        code, summary, _, _ = DriverOrderingAndAggregation.run_profile(
            self, 'release', extra=['--exclude-label', 'custom-label'],
            ctest_shard_inventory=inventory, ctest_shard_labelled=labelled,
            junit_help='absent', **commands)
        self.assertEqual(code, 0, summary['failures'])
        self.assertEqual(summary['excludeLabel'], 'custom-label')
        self.assertEqual(summary['ctestRegistered'], len(inventory))
        self.assertEqual(summary['ctestSelected'], len(set(inventory) - set(labelled)))
        self.assertEqual(summary['ctestRows'], summary['ctestSelected'])
        self.assertNotIn('ctestExcludedNames', summary)
        self.assertNotIn('ctestRegisteredNames', summary)
        self.assertIn('ctest-exclusion', stage_names(summary))
        command = next(stage['argv'] for stage in summary['stages'] if stage['name'] == 'ctest')
        self.assertEqual(command[command.index('-LE') + 1], 'custom-label')

    def test_full_driver_one_of_one_preserves_unsharded_execution_and_accounting(self):
        commands = {name: 0 for name in LAB_SHARD_GUARDS}
        for profile in ('release', 'debug', 'sanitizers', 'kernel'):
            with self.subTest(profile=profile):
                sharded = self.shard_summaries(1, profile=profile)[0]
                code, plain, _, _ = DriverOrderingAndAggregation.run_profile(
                    self, profile, ctest_shard_inventory=tuple(sharded['ctestRegisteredNames']),
                    ctest_shard_labelled=SHARD_SLOW_FIXTURE_NAMES,
                    ctest_skipped=tuple(sharded['ctestSkipped']), junit_help='absent', **commands)
                self.assertEqual(code, sharded['exitCode'])
                self.assertNotIn('ctestShard', plain)
                self.assertNotIn('ctestRan', plain)
                self.assertNotIn('ctestExcludedNames', plain)
                for key in ('status', 'failures', 'minTests', 'excludeLabel', 'ctestRegistered',
                            'ctestSelected', 'ctestRows', 'ctestTotal',
                            'ctestSkipped', 'ctestNotRun', 'ctestDisabled'):
                    self.assertEqual(plain[key], sharded[key], key)
                plain_command = next(stage['argv'] for stage in plain['stages']
                                     if stage['name'] == 'ctest')
                shard_command = next(stage['argv'] for stage in sharded['stages']
                                     if stage['name'] == 'ctest')
                plain_command = [arg.replace(plain['buildDir'], '<build>')
                                 for arg in plain_command]
                shard_command = [arg.replace(sharded['buildDir'], '<build>')
                                 for arg in shard_command]
                self.assertEqual(plain_command, shard_command)
                self.assertNotIn('-R', shard_command)

    def test_ctest_union_refuses_mismatched_hash_registry_configuration_and_indices(self):
        changes = (
            ('ctestRegistrySha256', '0' * 64),
            ('ctestRegistered', 15), ('ctestUnshardedSelected', 15),
            ('ctestPrivateFixturesOverlay', True), ('profile', 'sanitizers'),
            ('status', 'failed'), ('exitCode', 1), ('ctestRows', 0),
            ('failures', [{'stage': 'ctest', 'exitCode': 1}]),
            ('excludeLabel', None), ('ctestRan', None),
            ('ctestPrivateFixturesOverlay', 0), ('ctestSelected', True),
        )
        for key, value in changes:
            with self.subTest(key=key):
                summaries = self.shard_summaries(4)
                summaries[1][key] = value
                with self.assertRaises(ValueError):
                    ci_verify.validate_ctest_shard_union(summaries)
        for index, count in ((0, 4), (5, 4), (1, 9), (1, 4), (2, 3)):
            with self.subTest(index=index, count=count):
                summaries = self.shard_summaries(4)
                summaries[1]['ctestShard'] = {'index': index, 'count': count}
                with self.assertRaises((ValueError, ConfigError)):
                    ci_verify.validate_ctest_shard_union(summaries)
        summaries = self.shard_summaries(4)
        summaries[1]['ctestRegisteredNames'][-1] = 'replacement'
        with self.assertRaises(ValueError):
            ci_verify.validate_ctest_shard_union(summaries)
        with self.assertRaises(ValueError):
            ci_verify.validate_ctest_shard_union(self.shard_summaries(4)[:-1])
        empty = self.shard_summaries(4)
        empty[0]['ctestRan'] = []
        for key in ('ctestRows', 'ctestTotal', 'ctestSelected'):
            empty[0][key] = 0
        with self.assertRaisesRegex(ValueError, 'empty shard'):
            ci_verify.validate_ctest_shard_union(empty)

    def test_ctest_union_rechecks_global_floor_and_deferred_stage_owner(self):
        summaries = self.shard_summaries(4, extra=('--min-tests', str(MADE_UP_ROWS)))
        skipped = summaries[0]['ctestRan'].pop()
        summaries[0]['ctestSkipped'].append(skipped)
        summaries[0]['ctestRows'] -= 1
        with self.assertRaisesRegex(ValueError, 'unchanged global floor'):
            ci_verify.validate_ctest_shard_union(summaries)
        summaries = self.shard_summaries(4)
        original = next(stage for stage in summaries[0]['stages']
                        if stage['name'] in LAB_SHARD_GUARDS)
        summaries[0]['stages'].remove(original)
        with self.assertRaisesRegex(ValueError, 'shard 1 proof'):
            ci_verify.validate_ctest_shard_union(summaries)
        summaries[0]['stages'].append(original)
        self.assertIsNone(ci_verify.validate_ctest_shard_union(summaries))
        build = next(stage for stage in summaries[1]['stages'] if stage['name'] == 'build')
        build.update(status='deferred', exitCode=None, ownerShard=1)
        with self.assertRaisesRegex(ValueError, 'shard 1 proof'):
            ci_verify.validate_ctest_shard_union(summaries)

    def test_ctest_union_rejects_divided_floors_even_when_all_shards_agree(self):
        # The sharded private leg (release with the overlay) is not a case: no recipe shards it; test_green_overlay_present_all_private_rows_run and test_kernel_and_release_carry_a_row_floor_and_the_others_do_not hold it unsharded.
        for profile, overlay in (('release', False), ('kernel', False), ('kernel', True)):
            floor = LAB_SHARD_FLOORS[profile][overlay]
            with self.subTest(profile=profile, overlay=overlay):
                summaries = self.shard_summaries(4, profile=profile, overlay=overlay)
                self.assert_lab_shard_contract(summaries)
                for summary in summaries:
                    self.assertEqual(summary['minTests'], floor)
                    summary['minTests'] //= 4
                with self.assertRaisesRegex(ValueError, 'lowered the registration floor'):
                    ci_verify.validate_ctest_shard_union(summaries)

    def test_ctest_union_rejects_deferred_stages_with_the_wrong_owner_or_exit_code(self):
        for changes in ({'ownerShard': 2}, {'ownerShard': True}, {'exitCode': 0}):
            with self.subTest(changes=changes):
                summaries = self.shard_summaries(4)
                deferred = next(stage for stage in summaries[1]['stages']
                                if stage['name'] in LAB_SHARD_GUARDS)
                self.assertEqual(deferred['status'], 'deferred')
                deferred.update(changes)
                with self.assertRaisesRegex(ValueError, 'shard 1 proof'):
                    ci_verify.validate_ctest_shard_union(summaries)

    def test_ctest_union_requires_every_lab_stage_and_rejects_duplicate_stage_names(self):
        for profile in ('release', 'debug', 'sanitizers', 'kernel'):
            baseline = self.shard_summaries(2, profile=profile)
            local = LAB_SHARD_EVERY | (
                {'abi-providers-skipped'} if profile == 'kernel' else LAB_SHARD_ABI)
            if profile in ('release', 'kernel'):
                local |= {'examples-assert-live'}
            if profile == 'sanitizers':
                local |= {'sanitizer-public-flag'}
            for name in sorted(local):
                with self.subTest(profile=profile, missing=name):
                    summaries = json.loads(json.dumps(baseline))
                    summaries[1]['stages'] = [stage for stage in summaries[1]['stages']
                                              if stage['name'] != name]
                    with self.assertRaisesRegex(ValueError, 'did not prove required stage'):
                        ci_verify.validate_ctest_shard_union(summaries)
            summaries = json.loads(json.dumps(baseline))
            summaries[1]['stages'].append(dict(summaries[1]['stages'][0]))
            with self.assertRaisesRegex(ValueError, 'duplicated stage'):
                ci_verify.validate_ctest_shard_union(summaries)

    def test_ctest_union_refuses_a_consistently_filtered_unsharded_selection(self):
        summaries = self.shard_summaries(4)
        for summary in summaries:
            summary['ctestUnshardedSelectedNames'].pop()
            summary['ctestUnshardedSelected'] -= 1
        with self.assertRaisesRegex(ValueError, 'changed unsharded selection'):
            ci_verify.validate_ctest_shard_union(summaries)

    def test_declared_exclusion_union_rejects_hidden_names_and_excluded_rows(self):
        # Hiding the same excluded name on every leaf must also fail: that
        # name is still registered, but neither selected nor declared excluded.
        for profile in ('debug', 'sanitizers'):
            with self.subTest(profile=profile):
                baseline = self.shard_summaries(2, profile=profile)
                self.assertIsNone(ci_verify.validate_ctest_shard_union(baseline))
                hidden = json.loads(json.dumps(baseline))
                for summary in hidden:
                    summary['ctestExcludedNames'].pop()
                with self.assertRaisesRegex(ValueError, 'changed unsharded selection'):
                    ci_verify.validate_ctest_shard_union(hidden)
        baseline = self.shard_summaries(2)
        not_subtracted = json.loads(json.dumps(baseline))
        for summary in not_subtracted:
            summary['ctestUnshardedSelectedNames'] = list(summary['ctestRegisteredNames'])
            summary['ctestUnshardedSelected'] = summary['ctestRegistered']
        with self.assertRaisesRegex(ValueError, 'changed unsharded selection'):
            ci_verify.validate_ctest_shard_union(not_subtracted)
        for category in ('ctestRan', 'ctestSkipped', 'ctestNotRun', 'ctestDisabled'):
            with self.subTest(category=category):
                leaked = json.loads(json.dumps(baseline))
                leaf = leaked[0]
                leaf[category].append(leaf['ctestExcludedNames'][0])
                leaf['ctestSelected'] += 1
                if category != 'ctestDisabled':
                    leaf['ctestTotal'] += 1
                if category == 'ctestRan':
                    leaf['ctestRows'] += 1
                with self.assertRaisesRegex(ValueError, 'count/name disagreement'):
                    ci_verify.validate_ctest_shard_union(leaked)
        for excluded in (None, ['outsider'], baseline[0]['ctestExcludedNames'][::-1],
                         baseline[0]['ctestExcludedNames'] * 2):
            with self.subTest(excluded=excluded):
                invalid = json.loads(json.dumps(baseline))
                for summary in invalid:
                    summary['ctestExcludedNames'] = excluded
                with self.assertRaisesRegex(ValueError, 'invalid CTest excluded names'):
                    ci_verify.validate_ctest_shard_union(invalid)
        disagree = json.loads(json.dumps(baseline))
        disagree[1]['ctestExcludedNames'].pop()
        with self.assertRaisesRegex(ValueError, 'hash/configuration'):
            ci_verify.validate_ctest_shard_union(disagree)
        for profile, wrong_label in (('debug', None), ('release', 'slow'),
                                      ('sanitizers', None), ('kernel', 'slow')):
            with self.subTest(profile=profile):
                summaries = self.shard_summaries(2, profile=profile)
                for summary in summaries:
                    summary['excludeLabel'] = wrong_label
                with self.assertRaisesRegex(ValueError, 'hash/configuration'):
                    ci_verify.validate_ctest_shard_union(summaries)

    def test_ctest_union_requires_original_logs_for_authorized_absent_stage_skips(self):
        summaries = self.shard_summaries(
            2, **{'source-guard-c-abi': 'skip-77', 'prepare': 'skip-77'})

        def read_log(summary, stage):
            return (Path(summary['buildDir']) / stage['log']).read_text()

        self.assertIsNone(ci_verify.validate_ctest_shard_union(summaries, read_stage_log=read_log))
        with self.assertRaises(ValueError):
            ci_verify.validate_ctest_shard_union(summaries)
        for text in ('', 'SKIP private fixtures not present: \n', 'skipped\n'):
            with self.subTest(log=text):
                with self.assertRaises(ValueError):
                    ci_verify.validate_ctest_shard_union(
                        summaries, read_stage_log=lambda summary, stage: text)
        bad_path = json.loads(json.dumps(summaries))
        skipped = next(stage for stage in bad_path[0]['stages']
                       if stage['name'] == 'source-guard-c-abi')
        skipped['log'] = 'ci-logs/another-stage.log'
        with self.assertRaises(ValueError):
            ci_verify.validate_ctest_shard_union(bad_path, read_stage_log=read_log)
        overlay = json.loads(json.dumps(summaries))
        for summary in overlay:
            summary['ctestPrivateFixturesOverlay'] = True
        with self.assertRaises(ValueError):
            ci_verify.validate_ctest_shard_union(overlay, read_stage_log=read_log)
        unauthorized = self.shard_summaries(2)
        unauthorized[0]['stages'].append({
            'name': 'source-guard-unlisted', 'status': 'skipped', 'exitCode': 77,
            'log': 'ci-logs/source-guard-unlisted.log',
        })
        with self.assertRaisesRegex(ValueError, 'stage did not pass'):
            ci_verify.validate_ctest_shard_union(
                unauthorized, read_stage_log=lambda summary, stage:
                'SKIP private fixtures not present: tests/fixtures/unlisted\n')

    def test_ctest_union_refuses_nonrunning_rows_and_unsuccessful_owner_proofs(self):
        for category in ('ctestNotRun', 'ctestDisabled'):
            with self.subTest(category=category):
                summaries = self.shard_summaries(4)
                name = summaries[1]['ctestRan'].pop()
                summaries[1][category].append(name)
                summaries[1]['ctestRows'] -= 1
                if category == 'ctestDisabled':
                    summaries[1]['ctestTotal'] -= 1
                with self.assertRaisesRegex(ValueError, 'not-run or disabled'):
                    ci_verify.validate_ctest_shard_union(summaries)
        for status, code in (('failed', 1), ('passed', 1), ('skipped', 77)):
            with self.subTest(status=status, code=code):
                summaries = self.shard_summaries(4)
                proof = next(stage for stage in summaries[0]['stages']
                             if stage['name'] in LAB_SHARD_GUARDS)
                proof.update(status=status, exitCode=code)
                with self.assertRaisesRegex(ValueError, 'shard 1 proof'):
                    ci_verify.validate_ctest_shard_union(summaries)

    def test_sharded_stage_skip_requires_the_lab_literal_and_exact_allowlist(self):
        good = b'SKIP private fixtures not present: tests/fixtures/missing\n'
        for stage, output in (
                ('source-guard-c-abi', b'SKIP private fixtures not present: \n'),
                ('source-guard-c-abi', b'prefix ' + good),
                ('source-guard-c-abi', b'exit 77\n'),
                ('source-guard-unlisted', good)):
            with self.subTest(stage=stage, output=output):
                driver = self.shard_driver()
                driver.cfg.runner = mock.Mock(return_value=Completed(77, output))
                driver.invoke(stage, ['fixture-guard'], accept_skip=True)
                self.assertEqual(driver.stages[-1]['status'], 'failed')
                self.assertIn(stage, failure_stages(driver.summary))
        for shard in (None, '1/1'):
            # Keep the line-head unsharded acceptance rule unchanged, also
            # for 1/1's unsharded stage execution path.
            driver = self.shard_driver(shard=shard)
            driver.cfg.runner = mock.Mock(return_value=Completed(
                77, b'SKIP private fixtures not present: \n'))
            driver.invoke('source-guard-c-abi', ['fixture-guard'], accept_skip=True)
            self.assertEqual(driver.stages[-1]['status'], 'skipped')
        driver = self.shard_driver()
        driver.cfg.runner = mock.Mock(return_value=Completed(77, good))
        driver.invoke('abi-base', ['fixture-provider'], accept_skip=True)
        self.assertEqual(driver.stages[-1]['status'], 'skipped')
        self.assertEqual(driver.failures, [])

    def test_min_tests_must_be_a_positive_integer(self):
        for value in ('0', '-3'):
            with self.subTest(value=value):
                with self.assertRaises(ConfigError):
                    validate_config(parse_args(['kernel', '--min-tests', value]))
        with self.assertRaises(ConfigError):
            parse_args(['kernel', '--min-tests', 'many'])
        self.assertEqual(main(['kernel', '--min-tests', '0']), 2)

    def test_kernel_and_release_carry_a_row_floor_and_the_others_do_not(self):
        # The two campaign profiles carry the FULL overlay-present floor from
        # PRIVATE_FIXTURE_PROFILE_FLOORS; the module runs with the overlay
        # present, so that is the value validate_config resolves. --min-tests
        # replaces it verbatim.
        for name in ('kernel', 'release'):
            with self.subTest(profile=name):
                self.assertEqual(ci_verify.PROFILE[name].min_tests, FULL_FLOOR[name])
                # The module runs in the fixture-absent world: the effective
                # default is the table's absent floor. With the overlay set it
                # is the full population (proved in PrivateFixtureFloors), but
                # for release, the private leg, it is the pinned count.
                self.assertEqual(validate_config(parse_args([name])).min_tests,
                                 ABSENT_FLOOR[name])
                with mock.patch.dict(os.environ, {'PINEFORGE_PRIVATE_FIXTURES': '1'}):
                    self.assertEqual(validate_config(parse_args([name])).min_tests,
                                     FULL_FLOOR[name] - ABSENT_FLOOR[name]
                                     if name == 'release' else FULL_FLOOR[name])
                self.assertEqual(
                    validate_config(parse_args([name, '--min-tests', '9'])).min_tests, 9)
        for name in ('debug', 'sanitizers', 'native'):
            with self.subTest(profile=name):
                self.assertIsNone(ci_verify.PROFILE[name].min_tests)
                self.assertIsNone(validate_config(parse_args([name])).min_tests)
                self.assertEqual(
                    validate_config(parse_args([name, '--min-tests', '9'])).min_tests, 9)

    def test_ctest_row_count_reads_the_closing_summary(self):
        # CTest omits the failed clause when nothing failed (ctest 4.4 prints
        # '100% tests passed out of N'); older summaries spell it out.
        self.assertEqual(ctest_row_count(b'100% tests passed out of 164\n'), 164)
        self.assertEqual(ctest_row_count(b'100% tests passed, 0 tests failed out of 164\n'), 164)
        self.assertEqual(ctest_row_count(b'0% tests passed, 1 tests failed out of 1\n'), 1)
        self.assertEqual(ctest_row_count(
            b'98% tests passed, 3 tests failed out of 158\n\nThe following tests FAILED:\n'), 158)
        self.assertIsNone(ctest_row_count(b'No tests were found!!!\n'))
        self.assertIsNone(ctest_row_count(b''))

    def test_ctest_rows_reads_a_real_ctest_run(self):
        # The installed CTest over a hand-written inventory, so the reader is
        # pinned to CTest's own output rather than a transcription of it. Three
        # rows run (pass, fail, abort), two skip (return code, regex), one
        # cannot start and one is disabled. CTest's own count, 6, includes
        # the skipped and the not-run rows; 3 ran.
        python = sys.executable
        inventory = '\n'.join((
            f'add_test(ran_pass "{python}" "-c" "raise SystemExit(0)")',
            f'add_test(ran_fail "{python}" "-c" "raise SystemExit(3)")',
            f'add_test(ran_abort "{python}" "-c" "__import__(\'os\').abort()")',
            f'add_test(skip_code "{python}" "-c" "raise SystemExit(77)")',
            'set_tests_properties(skip_code PROPERTIES SKIP_RETURN_CODE 77)',
            f'add_test(skip_regex "{python}" "-c" "print(\'SKIP ME\')")',
            'set_tests_properties(skip_regex PROPERTIES SKIP_REGULAR_EXPRESSION "SKIP ME")',
            f'add_test(disabled_row "{python}" "-c" "raise SystemExit(0)")',
            'set_tests_properties(disabled_row PROPERTIES DISABLED TRUE)',
            'add_test(not_run_row "/nonexistent/ci-verify-missing-executable")',
        ))
        with tempfile.TemporaryDirectory() as temporary:
            (Path(temporary) / 'CTestTestfile.cmake').write_text(inventory + '\n')
            result = default_runner(
                ['ctest', '--test-dir', temporary, '--output-on-failure', '--no-tests=error',
                 '--parallel', '2'], stream_output=False)
        output = result.stdout.decode('utf-8', 'replace')
        self.assertNotEqual(result.returncode, 0, output)
        rows = ctest_rows(result.stdout)
        self.assertEqual(ctest_row_count(result.stdout), 6, output)
        self.assertEqual(rows.total, 6, output)
        self.assertEqual(rows.ran, 3, output)
        self.assertEqual(sorted(rows.skipped), ['skip_code', 'skip_regex'])
        self.assertEqual(rows.not_run, ('not_run_row',))
        self.assertEqual(rows.disabled, ('disabled_row',))

    def test_ctest_rows_counts_failed_rows_as_run_and_names_the_rest(self):
        rows = ctest_rows(b'100% tests passed out of 164\n')
        self.assertEqual((rows.total, rows.ran, rows.not_counted()), (164, 164, ''))
        rows = ctest_rows(b'97% tests passed, 1 tests failed out of 30\n\n'
                          b'The following tests FAILED:\n\t  5 - test_slow (Timeout)\n')
        self.assertEqual((rows.total, rows.ran, rows.not_run), (30, 30, ()))
        rows = ctest_rows(ctest_output(9, skipped=['a', 'b'], not_run=['c']))
        self.assertEqual((rows.total, rows.ran), (9, 6))
        self.assertEqual(rows.not_counted(), '; not counted: 2 skipped (a, b), 1 not run (c)')
        self.assertIsNone(ctest_rows(b'No tests were found!!!\n'))

    def test_ctest_rows_fails_closed_on_lists_it_cannot_read(self):
        # A failed count the FAILED list does not match, a Skipped result line
        # the did-not-run list does not name (or the reverse), more rows not
        # run than CTest counted: each raises, so the floor refuses the run
        # rather than guess which rows ran.
        unreadable = (
            b'98% tests passed, 3 tests failed out of 158\n\nThe following tests FAILED:\n',
            b'  1/5 Test  #1: a .....***Skipped   0.01 sec\n\n100% tests passed out of 5\n',
            b'100% tests passed out of 5\n\nThe following tests did not run:\n\t  1 - a (Skipped)\n',
            b'  1/1 Test #1: a ...***Skipped   0.01 sec\n  2/1 Test #2: b ...***Skipped   0.01 sec\n'
            b'\n100% tests passed out of 1\n\nThe following tests did not run:\n'
            b'\t  1 - a (Skipped)\n\t  2 - b (Skipped)\n',
        )
        for output in unreadable:
            with self.subTest(output=output):
                with self.assertRaises(ValueError):
                    ctest_rows(output)


class ProfileOptions(unittest.TestCase):
    def definitions(self, profile: str, extra=None, which=shutil.which):
        args = parse_args([profile, '--build-dir', 'tmp-build', *(extra or [])], source=ROOT)
        cfg = validate_config(args, which=which)
        return cmake_cache_definitions(cfg), cmake_configure_argv(cfg)

    def test_generator_defaults_to_ninja_for_sanitizer_shards(self):
        with mock.patch('ci_verify.shutil.which', return_value='/tools/ninja') as lookup:
            _, argv = self.definitions('sanitizers', ['--ctest-shard', '1/2'])
        self.assertEqual(argv.count('-G'), 1)
        self.assertEqual(argv[argv.index('-G') + 1], 'Ninja')
        lookup.assert_called_once_with('ninja')

    def test_generator_honors_explicit_choice(self):
        with mock.patch('ci_verify.shutil.which', return_value='/tools/ninja') as lookup:
            _, argv = self.definitions(
                'sanitizers', ['--ctest-shard', '1/2', '--generator', 'Unix Makefiles'])
        self.assertEqual(argv.count('-G'), 1)
        self.assertEqual(argv[argv.index('-G') + 1], 'Unix Makefiles')
        lookup.assert_not_called()

    def test_generator_leaves_whole_builds_to_cmake(self):
        for profile in ('release', 'debug', 'kernel'):
            with self.subTest(profile=profile), \
                    mock.patch('ci_verify.shutil.which', return_value='/tools/ninja') as lookup:
                _, argv = self.definitions(profile)
                self.assertNotIn('-G', argv)
                lookup.assert_not_called()

    def test_generator_reports_missing_ninja(self):
        from io import StringIO

        with mock.patch('ci_verify.shutil.which', return_value=None) as lookup, \
                mock.patch('sys.stdout', new_callable=StringIO) as output:
            _, argv = self.definitions('sanitizers', ['--ctest-shard', '1/2'])
        self.assertNotIn('-G', argv)
        self.assertEqual(output.getvalue().splitlines(), [
            "ci_verify: selected build uses CMake's default generator because ninja was not found on PATH"])
        lookup.assert_called_once_with('ninja')

    def test_generator_stops_before_cmake_on_cache_mismatch(self):
        from io import StringIO

        with tempfile.TemporaryDirectory() as temporary:
            build = Path(temporary)
            (build / 'CMakeCache.txt').write_text('CMAKE_GENERATOR:INTERNAL=Unix Makefiles\n')
            scripted = Scripted(build, ROOT, 'sanitizers', configure=1)
            with mock.patch('ci_verify.shutil.which', return_value='/tools/ninja'), \
                    mock.patch('sys.stderr', new_callable=StringIO) as errors:
                code = run_driver('sanitizers', build, scripted, extra=['--ctest-shard', '1/2'])
            self.assertEqual(code, 1)
            self.assertEqual(failure_stages(load_summary(build)), ['configure'])
            cmake_calls = [argv[:2] for argv in scripted.invocations if argv[0] == 'cmake']
            self.assertEqual(errors.getvalue().splitlines(), [
                'ci_verify: this build directory was made with another generator; '
                'delete it or pass --generator'], cmake_calls)
            self.assertEqual(cmake_calls, [])

    def test_release_keeps_tutorial_on_native_off(self):
        values, argv = self.definitions('release')
        self.assertEqual(values['CMAKE_BUILD_TYPE'], 'Release')
        self.assertEqual(values['PINEFORGE_BUILD_TUTORIAL'], 'ON')
        self.assertEqual(values['PINEFORGE_BUILD_LIVE_RUNNER'], 'OFF')
        self.assertEqual(values['PINEFORGE_ENABLE_SANITIZERS'], 'OFF')
        self.assertEqual(values['PINEFORGE_BUILD_TESTS'], 'ON')
        self.assertEqual(values['PINEFORGE_REQUIRE_ABI_RECEIPTS'], 'ON')
        self.assertEqual(values['PINEFORGE_VERSION_SOURCE'], 'FILE')
        self.assertIn('-DPINEFORGE_VERSION_SOURCE=FILE', argv)
        self.assertNotIn('AUTO', ''.join(argv))

    def test_debug_explicit(self):
        values, _ = self.definitions('debug')
        self.assertEqual(values['CMAKE_BUILD_TYPE'], 'Debug')
        self.assertEqual(values['PINEFORGE_BUILD_TUTORIAL'], 'ON')
        self.assertEqual(values['PINEFORGE_BUILD_LIVE_RUNNER'], 'OFF')
        self.assertEqual(values['PINEFORGE_ENABLE_SANITIZERS'], 'OFF')

    def test_sanitizers_public_flag_expected_and_native_off(self):
        values, argv = self.definitions('sanitizers')
        self.assertEqual(values['CMAKE_BUILD_TYPE'], 'Debug')
        self.assertEqual(values['PINEFORGE_ENABLE_SANITIZERS'], 'ON')
        self.assertEqual(values['PINEFORGE_BUILD_LIVE_RUNNER'], 'OFF')
        self.assertEqual(values['PINEFORGE_BUILD_TUTORIAL'], 'ON')
        self.assertEqual(values['CMAKE_C_FLAGS_DEBUG'], '-g1')
        self.assertEqual(values['CMAKE_CXX_FLAGS_DEBUG'], '-g1')
        self.assertIn('-DCMAKE_C_FLAGS_DEBUG=-g1', argv)
        self.assertIn('-DCMAKE_CXX_FLAGS_DEBUG=-g1', argv)
        self.assertIn('-DPINEFORGE_ENABLE_SANITIZERS=ON', argv)

    def test_live_sanitizers_enable_runner_and_gate_websockets_without_opt_in(self):
        values, _ = self.definitions('live-sanitizers')
        self.assertEqual(values['CMAKE_BUILD_TYPE'], 'Debug')
        self.assertEqual(values['PINEFORGE_BUILD_LIVE_RUNNER'], 'ON')
        self.assertEqual(values['PINEFORGE_ENABLE_SANITIZERS'], 'ON')
        self.assertEqual(values['CMAKE_C_FLAGS_DEBUG'], '-g1')
        self.assertEqual(values['CMAKE_CXX_FLAGS_DEBUG'], '-g1')
        self.assertEqual(values['PINEFORGE_BUILD_SOURCE_LAYER'], 'ON')
        self.assertEqual(values['PINEFORGE_BUILD_TUTORIAL'], 'OFF')
        cfg = validate_config(parse_args(['live-sanitizers'], source=ROOT))
        present = (ROOT / 'runner' / 'transport.cpp').is_file()
        self.assertEqual(cfg.require_websocket, present)
        self.assertEqual(cfg.min_tests, LIVE_SANITIZERS_MIN_TESTS - int(not present))
        with self.assertRaisesRegex(ConfigError, 'must run every runner row'):
            self.definitions('live-sanitizers', ['--exclude-label', 'slow'])

    def test_live_sanitizers_config_follows_transport_presence_and_preserves_overrides(self):
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary) / 'source'
            transport = source / 'runner' / 'transport.cpp'
            transport.parent.mkdir(parents=True)
            for present in (True, False):
                if present:
                    transport.write_text('int transport_fixture;\n')
                else:
                    transport.unlink()
                with self.subTest(transport_present=present):
                    args = parse_args(['live-sanitizers'], source=source)
                    cfg = validate_config(args, source=source)
                    self.assertEqual(cfg.require_websocket, present)
                    self.assertEqual(cfg.min_tests, LIVE_SANITIZERS_MIN_TESTS - int(not present))
                    override = validate_config(parse_args(
                        ['live-sanitizers', '--min-tests', '4', '--require-websocket'],
                        source=source), source=source)
                    self.assertTrue(override.require_websocket)
                    self.assertEqual(override.min_tests, 4)

    def test_live_tsan_is_separate_and_requires_complete_runner_coverage(self):
        values, _ = self.definitions('live-tsan')
        self.assertEqual(values['CMAKE_BUILD_TYPE'], 'Debug')
        self.assertEqual(values['PINEFORGE_BUILD_LIVE_RUNNER'], 'ON')
        self.assertEqual(values['PINEFORGE_LIVE_TSAN'], 'ON')
        self.assertEqual(values['PINEFORGE_ENABLE_SANITIZERS'], 'OFF')
        config = validate_config(parse_args(['live-tsan'], source=ROOT))
        self.assertEqual(config.require_websocket, (ROOT / 'runner' / 'transport.cpp').is_file())
        self.assertEqual(config.min_tests, LIVE_SANITIZERS_MIN_TESTS)
        with self.assertRaisesRegex(ConfigError, 'must run every runner row'):
            self.definitions('live-tsan', ['--exclude-label', 'slow'])
        self.assertIn('native_live_routing_e2e', ci_verify.runner_e2e_test_names(ROOT))
        # Corpus equivalence requires every probe row instead of its old parent.
        probes = driver_probes((ROOT / 'tests' / 'native_live_equivalence_e2e.py').read_text())
        expected = {path.stem for path in (ROOT / 'tests').glob('native_live*_e2e.py')}
        expected.remove('native_live_equivalence_e2e')
        expected.update('native_live_equivalence_e2e_' + probe for probe in probes)
        self.assertEqual(ci_verify.runner_e2e_test_names(ROOT),
                         expected)

    def test_kernel_drops_the_source_layer_and_keeps_the_live_runner(self):
        values, argv = self.definitions('kernel')
        self.assertEqual(values['CMAKE_BUILD_TYPE'], 'Release')
        self.assertEqual(values['PINEFORGE_BUILD_SOURCE_LAYER'], 'OFF')
        self.assertEqual(values['PINEFORGE_BUILD_LIVE_RUNNER'], 'ON')
        self.assertEqual(values['PINEFORGE_BUILD_TUTORIAL'], 'OFF')
        self.assertEqual(values['PINEFORGE_ENABLE_SANITIZERS'], 'OFF')
        self.assertIn('-DPINEFORGE_BUILD_SOURCE_LAYER=OFF', argv)

    def test_examples_build_in_release_and_kernel_only(self):
        # Before audit lane N4 every profile pinned PINEFORGE_BUILD_EXAMPLES=OFF,
        # so the example_* ctest rows never ran in any gate.
        for name in ('release', 'kernel'):
            with self.subTest(profile=name):
                values, argv = self.definitions(name)
                self.assertEqual(values['PINEFORGE_BUILD_EXAMPLES'], 'ON')
                self.assertIn('-DPINEFORGE_BUILD_EXAMPLES=ON', argv)
        for name in ('debug', 'sanitizers', 'native'):
            with self.subTest(profile=name):
                values, _ = self.definitions(name)
                self.assertEqual(values['PINEFORGE_BUILD_EXAMPLES'], 'OFF')

    def test_every_other_profile_keeps_the_source_layer(self):
        for name in ('release', 'debug', 'sanitizers', 'native'):
            with self.subTest(profile=name):
                values, _ = self.definitions(name)
                self.assertEqual(values['PINEFORGE_BUILD_SOURCE_LAYER'], 'ON')

    def test_native_live_on_tutorial_off(self):
        curl = tempfile.TemporaryDirectory()
        self.addCleanup(curl.cleanup)
        values, argv = self.definitions(
            'native', extra=['--generator', 'Ninja', '--curl-dir', curl.name, '--require-websocket'])
        self.assertEqual(values['PINEFORGE_BUILD_LIVE_RUNNER'], 'ON')
        self.assertEqual(values['PINEFORGE_BUILD_TUTORIAL'], 'OFF')
        self.assertEqual(values['PINEFORGE_ENABLE_SANITIZERS'], 'OFF')
        self.assertEqual(values['CURL_DIR'], str(Path(curl.name).resolve()))
        self.assertIn('-G', argv)
        self.assertIn('Ninja', argv)


class CTestTargetMapping(unittest.TestCase):
    """Exercise generated registries and real producers, including unbuilt commands."""

    def needs(self, generator):
        """A reader's machine may lack ninja: these builds are skipped there. Our own runs set CI and have to have it."""
        if generator == 'Ninja' and shutil.which('ninja') is None and not os.environ.get('CI'):
            self.skipTest('ninja is not on PATH (on Debian and Ubuntu: the package ninja-build)')

    def project(self, generator):
        self.needs(generator)
        temporary = tempfile.TemporaryDirectory(prefix='ci-selected-build-')
        self.addCleanup(temporary.cleanup)
        source = Path(temporary.name) / 'source'
        build = Path(temporary.name) / 'build with spaces'
        source.mkdir()
        (source / 'reader.cpp').write_text(
            '#include <fstream>\n#include <string>\n'
            'int main(int argc, char** argv) {\n'
            '  if (argc != 3) return 2;\n'
            '  std::ifstream input(argv[1]); int value = 0;\n'
            '  if (!(input >> value)) return 3;\n'
            '  return value == std::stoi(argv[2]) ? 0 : 4;\n}\n')
        (source / 'module.cpp').write_text(
            'extern "C" int selected_fixture_value(int value) { return value + 1; }\n')
        (source / 'CMakeLists.txt').write_text(
            'cmake_minimum_required(VERSION 3.16)\nproject(closure LANGUAGES CXX)\n'
            'if(POLICY CMP0110)\n  cmake_policy(SET CMP0110 NEW)\nendif()\n'
            'enable_testing()\n'
            'add_executable(reader reader.cpp)\n'
            'set_target_properties(reader PROPERTIES OUTPUT_NAME renamed-reader)\n'
            'add_executable(unrelated reader.cpp)\n'
            'add_library(required_module MODULE module.cpp)\n'
            'set_target_properties(required_module PROPERTIES OUTPUT_NAME "required module")\n'
            'add_library(environment_module MODULE module.cpp)\n'
            'add_library(package_only MODULE module.cpp)\n'
            'install(TARGETS package_only LIBRARY DESTINATION lib)\n'
            'file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/input.txt" "41\\n")\n'
            'add_test(NAME "row [reader]" COMMAND reader '
            '"${CMAKE_CURRENT_BINARY_DIR}/input.txt" 41)\n'
            'set_tests_properties("row [reader]" PROPERTIES '
            'REQUIRED_FILES "$<TARGET_FILE:required_module>" '
            'ENVIRONMENT "SELECTED_MODULE=$<TARGET_FILE:environment_module>")\n'
            'add_test(NAME other COMMAND unrelated '
            '"${CMAKE_CURRENT_BINARY_DIR}/input.txt" 42)\n')
        configured = default_runner(
            ['cmake', '-S', str(source), '-B', str(build), '-G', generator],
            stream_output=False)
        self.assertEqual(configured.returncode, 0, configured.stdout.decode())
        return source, build

    def inventory(self, build, *filters):
        result = default_runner(
            ['ctest', '--test-dir', str(build), '--show-only=json-v1', *filters],
            stream_output=False)
        self.assertEqual(result.returncode, 0, result.stdout.decode())
        return result.stdout

    def archive_project(self, generator):
        self.needs(generator)
        temporary = tempfile.TemporaryDirectory(prefix='ci-static-install-')
        self.addCleanup(temporary.cleanup)
        source = Path(temporary.name) / 'source'
        build = Path(temporary.name) / 'build'
        source.mkdir()
        (source / 'value.cpp').write_text('int transform(int value) { return value * 3 + 1; }\n')
        (source / 'reader.cpp').write_text(
            '#include <string>\nint transform(int);\n'
            'int main(int argc, char** argv) {\n'
            '  if (argc != 3) return 2;\n'
            '  return transform(std::stoi(argv[1])) == std::stoi(argv[2]) ? 0 : 3;\n}\n')
        (source / 'CMakeLists.txt').write_text(
            'cmake_minimum_required(VERSION 3.16)\nproject(archives LANGUAGES CXX)\n'
            'if(POLICY CMP0110)\n  cmake_policy(SET CMP0110 NEW)\nendif()\n'
            'enable_testing()\n'
            'add_library(archive_core STATIC value.cpp)\n'
            'set_target_properties(archive_core PROPERTIES OUTPUT_NAME renamed-core '
            'ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/lib")\n'
            'add_executable(archive_reader reader.cpp)\n'
            'target_link_libraries(archive_reader PRIVATE archive_core)\n'
            'set_target_properties(archive_reader PROPERTIES OUTPUT_NAME renamed-reader '
            'RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")\n'
            'add_executable(install_tool reader.cpp)\n'
            'target_link_libraries(install_tool PRIVATE archive_core)\n'
            'set_target_properties(install_tool PROPERTIES OUTPUT_NAME shipped-tool '
            'RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")\n'
            'add_executable(unrelated reader.cpp)\n'
            'target_link_libraries(unrelated PRIVATE archive_core)\n'
            'install(TARGETS archive_core install_tool '
            'ARCHIVE DESTINATION lib RUNTIME DESTINATION bin)\n'
            'add_test(NAME "archive [reader]" COMMAND archive_reader 7 22)\n'
            'set_tests_properties("archive [reader]" PROPERTIES '
            'REQUIRED_FILES "$<TARGET_FILE:archive_core>")\n'
            'add_test(NAME other-archive COMMAND unrelated 8 25)\n')
        configured = default_runner(
            ['cmake', '-S', str(source), '-B', str(build), '-G', generator],
            stream_output=False)
        self.assertEqual(configured.returncode, 0, configured.stdout.decode())
        return build

    def test_real_static_archive_and_executable_install_inputs_under_both_generators(self):
        for generator in ('Unix Makefiles', 'Ninja'):
            with self.subTest(generator=generator):
                build = self.archive_project(generator)
                before = self.inventory(build)
                names = ('archive [reader]', 'other-archive')
                self.assertEqual(sorted(row['name'] for row in json.loads(before)['tests']),
                                 sorted(names))
                # These paths and producers are declared in the project above,
                # independently of the manifest and inventory being checked.
                self.assertEqual(ci_verify.ctest_target_output_manifest(build), {
                    build / 'lib/librenamed-core.a': 'archive_core',
                    build / 'bin/renamed-reader': 'archive_reader',
                    build / 'bin/shipped-tool': 'install_tool',
                    build / 'unrelated': 'unrelated',
                })
                plan = ci_verify.ctest_build_inventory(
                    before, build, names, ('archive [reader]',), include_install=True,
                    archive_targets=('archive_core',))
                self.assertEqual(plan['targetMap'], {
                    'archive [reader]': ['archive_core', 'archive_reader'],
                    'other-archive': ['unrelated'],
                })
                self.assertEqual(plan['installOutputs'], {
                    'lib/librenamed-core.a': 'archive_core', 'bin/shipped-tool': 'install_tool'})
                self.assertEqual(plan['installTargets'], ['archive_core', 'install_tool'])
                self.assertEqual(plan['buildTargets'],
                                 ['archive_core', 'archive_reader', 'install_tool'])
                self.assertFalse((build / 'lib/librenamed-core.a').exists())
                built = default_runner(
                    ['cmake', '--build', str(build), '--parallel', '2', '--verbose',
                     '--target', *plan['buildTargets']], stream_output=False)
                self.assertEqual(built.returncode, 0, built.stdout.decode())
                self.assertTrue((build / 'lib/librenamed-core.a').read_bytes().startswith(b'!<arch>\n'))
                self.assertFalse((build / 'unrelated').exists())
                after = ci_verify.ctest_build_inventory(
                    self.inventory(build), build, names, ('archive [reader]',),
                    include_install=True, archive_targets=('archive_core',))
                self.assertEqual(after, plan)
                ci_verify.check_ctest_build_outputs(plan, build)
                ran = default_runner(
                    ['ctest', '--test-dir', str(build), '--output-on-failure',
                     '--no-tests=error', '-R', r'^archive \[reader\]$'], stream_output=False)
                self.assertEqual(ran.returncode, 0, ran.stdout.decode())
                self.assertEqual(ci_verify.ctest_shard_evidence(
                    ran.stdout, ('archive [reader]',))['ran'], ['archive [reader]'])
                prefix = build / 'prefix'
                installed = default_runner(
                    ['cmake', '--install', str(build), '--prefix', str(prefix)],
                    stream_output=False)
                self.assertEqual(installed.returncode, 0, installed.stdout.decode())
                self.assertEqual((prefix / 'lib/librenamed-core.a').read_bytes(),
                                 (build / 'lib/librenamed-core.a').read_bytes())
                checked = default_runner(
                    [str(prefix / 'bin/shipped-tool'), '11', '34'], stream_output=False)
                self.assertEqual(checked.returncode, 0, checked.stdout.decode())
                wrong = default_runner(
                    [str(prefix / 'bin/shipped-tool'), '11', '35'], stream_output=False)
                self.assertNotEqual(wrong.returncode, 0, wrong.stdout.decode())

    def ninja_project(self, raw_outputs):
        temporary = tempfile.TemporaryDirectory(prefix='ci-ninja-paths-')
        self.addCleanup(temporary.cleanup)
        build = Path(temporary.name)
        directory = build / 'CMakeFiles/ninja_product.dir'
        directory.mkdir(parents=True)
        (build / 'CMakeFiles/TargetDirectories.txt').write_text(str(directory) + '\n')
        (build / 'build.ninja').write_text(
            f'build {raw_outputs}: CXX_MODULE_LIBRARY_LINKER__ninja_product_ object.o\n'
            '  OBJECT_DIR = CMakeFiles/ninja_product.dir\n'
            '  TARGET_FILE = "shell formatted product.so"\n')
        return build

    def test_ninja_declared_outputs_decode_supported_escapes_and_separators(self):
        for raw, paths in (
                ('libescaped$ space.so', ('libescaped space.so',)),
                ('libescaped$:colon.so', ('libescaped:colon.so',)),
                ('libfirst.so libsecond.so', ('libfirst.so', 'libsecond.so')),
                ('libexplicit.so | libimplicit.so', ('libexplicit.so', 'libimplicit.so'))):
            with self.subTest(outputs=raw):
                build = self.ninja_project(raw)
                self.assertEqual(ci_verify.ctest_target_output_manifest(build),
                                 {build / path: 'ninja_product' for path in paths})

    def test_ninja_unresolved_invalid_and_dollar_paths_fail_closed(self):
        for raw, message in (
                ('lib$variable.so', 'unresolved generated Ninja link path'),
                ('lib${variable}.so', 'unresolved generated Ninja link path'),
                ('libbad$/escape.so', 'unresolved generated Ninja link path'),
                # $$ is valid Ninja syntax, but register() currently refuses
                # the decoded dollar. This pins that supported-scope limit.
                ('libliteral$$dollar.so', 'unresolved generated output'),
                # The dangling dollar consumes the edge colon as an escape,
                # leaving no supported link edge; it must not yield a manifest.
                ('libdangling$', 'no supported generated link producers')):
            with self.subTest(outputs=raw):
                build = self.ninja_project(raw)
                with self.assertRaisesRegex(ValueError, message):
                    ci_verify.ctest_target_output_manifest(build)

    def test_real_make_and_ninja_build_only_selected_producers_and_install_inputs(self):
        # These are real configure/build/CTest/install operations over a tiny
        # independent project. They are not a replacement for engine runtime proof.
        for generator in ('Unix Makefiles', 'Ninja'):
            with self.subTest(generator=generator):
                _, build = self.project(generator)
                before = self.inventory(build)
                names = tuple(test['name'] for test in json.loads(before)['tests'])
                plan = ci_verify.ctest_build_inventory(
                    before, build, names, ('row [reader]',), include_install=True,
                    archive_targets=())
                self.assertEqual(plan['buildTargets'],
                                 ['environment_module', 'package_only', 'reader', 'required_module'])
                self.assertEqual(plan['targetMap']['row [reader]'],
                                 ['environment_module', 'reader', 'required_module'])
                self.assertEqual(plan['installTargets'], ['package_only'])
                self.assertFalse((build / 'renamed-reader').exists())
                built = default_runner(
                    ['cmake', '--build', str(build), '--parallel', '2',
                     '--target', *plan['buildTargets']], stream_output=False)
                self.assertEqual(built.returncode, 0, built.stdout.decode())
                self.assertFalse((build / 'unrelated').exists())
                after = ci_verify.ctest_build_inventory(
                    self.inventory(build), build, names, ('row [reader]',),
                    include_install=True, archive_targets=())
                self.assertEqual(after, plan)
                ci_verify.check_ctest_build_outputs(plan, build)
                ran = default_runner(
                    ['ctest', '--test-dir', str(build), '--output-on-failure',
                     '--no-tests=error', '-R', r'^row \[reader\]$'], stream_output=False)
                self.assertEqual(ran.returncode, 0, ran.stdout.decode())
                self.assertEqual(ci_verify.ctest_shard_evidence(
                    ran.stdout, ('row [reader]',))['ran'], ['row [reader]'])
                installed = default_runner(
                    ['cmake', '--install', str(build), '--prefix', str(build / 'prefix')],
                    stream_output=False)
                self.assertEqual(installed.returncode, 0, installed.stdout.decode())
                # A genuine wrong-input mutation must fail the very executable
                # just built; no CTest output or success predicate is replaced.
                (build / 'input.txt').write_text('40\n')
                negative = default_runner(
                    ['ctest', '--test-dir', str(build), '--output-on-failure',
                     '--no-tests=error', '-R', r'^row \[reader\]$'], stream_output=True)
                self.assertNotEqual(negative.returncode, 0, negative.stdout.decode())

    def test_unmapped_commands_properties_and_install_inputs_fail_closed(self):
        _, build = self.project('Unix Makefiles')
        document = json.loads(self.inventory(build))
        names = tuple(row['name'] for row in document['tests'])
        selected = ('row [reader]',)
        for location in ('command', 'REQUIRED_FILES', 'ENVIRONMENT'):
            changed = json.loads(json.dumps(document))
            row = next(row for row in changed['tests'] if row['name'] == selected[0])
            if location == 'command':
                row['command'] = [str(build / 'missing-reader')]
            else:
                prop = next(prop for prop in row['properties'] if prop['name'] == location)
                prop['value'] = (str(build / 'missing.so') if location == 'REQUIRED_FILES'
                                 else 'SELECTED_MODULE=' + str(build / 'missing.so'))
            with self.subTest(location=location), self.assertRaisesRegex(
                    ValueError, 'producer'):
                ci_verify.ctest_build_inventory(
                    json.dumps(changed).encode(), build, names, selected,
                    include_install=True, archive_targets=())
        install = build / 'cmake_install.cmake'
        install.write_text(install.read_text().replace('libpackage_only.so', 'libmissing.so'))
        with self.assertRaisesRegex(ValueError, 'install.*producer'):
            ci_verify.ctest_build_inventory(
                json.dumps(document).encode(), build, names, selected,
                include_install=True, archive_targets=())

    def test_registry_and_command_changes_cannot_reuse_a_build_plan(self):
        _, build = self.project('Unix Makefiles')
        output = self.inventory(build)
        document = json.loads(output)
        names = tuple(row['name'] for row in document['tests'])
        plan = ci_verify.ctest_build_inventory(
            output, build, names, ('row [reader]',), archive_targets=())
        with self.assertRaisesRegex(ValueError, 'registry'):
            ci_verify.ctest_build_inventory(
                output, build, (*names, 'lost row'), ('row [reader]',), archive_targets=())
        changed = json.loads(output)
        row = next(row for row in changed['tests'] if row['name'] == 'row [reader]')
        row['command'] = [str(build / 'unrelated'), str(build / 'input.txt'), '41']
        other = ci_verify.ctest_build_inventory(
            json.dumps(changed).encode(), build, names, ('row [reader]',), archive_targets=())
        self.assertNotEqual(other, plan)
        self.assertIn('unrelated', other['buildTargets'])
        self.assertNotIn('reader', other['buildTargets'])
        with self.assertRaisesRegex(ValueError, 'missing build output'):
            ci_verify.check_ctest_build_outputs(plan, build)

    def test_relative_product_arguments_use_ctest_working_directory(self):
        _, build = self.project('Ninja')
        document = json.loads(self.inventory(build))
        names = tuple(row['name'] for row in document['tests'])
        outputs = ci_verify.ctest_target_output_manifest(build)
        relative = {target: os.path.relpath(path, build) for path, target in outputs.items()}
        row = next(row for row in document['tests'] if row['name'] == 'row [reader]')
        row['command'] = ['./' + relative['reader'], str(build / 'input.txt'), '41']
        environment = next(prop for prop in row['properties'] if prop['name'] == 'ENVIRONMENT')
        environment['value'] = ['SELECTED_MODULE=' + relative['environment_module']]
        plan = ci_verify.ctest_build_inventory(
            json.dumps(document).encode(), build, names, ('row [reader]',), archive_targets=())
        self.assertEqual(plan['buildTargets'], ['environment_module', 'reader', 'required_module'])
        environment['value'] = ['SELECTED_MODULE=unowned-module.so']
        with self.assertRaisesRegex(ValueError, 'relative binary input has no producer'):
            ci_verify.ctest_build_inventory(
                json.dumps(document).encode(), build, names, ('row [reader]',), archive_targets=())

    def test_generated_command_recovery_follows_only_the_active_registry(self):
        with tempfile.TemporaryDirectory(prefix='ci-ctest-source-') as temporary:
            build = Path(temporary)
            (build / 'child').mkdir()
            (build / 'old-provider').mkdir()
            (build / 'CTestTestfile.cmake').write_text(
                '# add_test(ignored bad)\nsubdirs("child")\n')
            (build / 'child/CTestTestfile.cmake').write_text(
                'add_test([=[row (one)]=] "/python with spaces" '
                '"a\\\"b" [==[literal;argument]==])\n')
            (build / 'old-provider/CTestTestfile.cmake').write_text(
                'add_test([=[row (one)]=] "/wrong")\n')
            self.assertEqual(ci_verify.ctest_configure_commands(build), {
                'row (one)': ('/python with spaces', 'a"b', 'literal;argument')})
            (build / 'child/CTestTestfile.cmake').write_text('add_test("broken" "unterminated)\n')
            with self.assertRaisesRegex(ValueError, 'unterminated'):
                ci_verify.ctest_configure_commands(build)

    def test_fixture_rows_are_built_and_an_incomplete_fixture_selection_is_refused(self):
        _, build = self.project('Ninja')
        document = json.loads(self.inventory(build))
        by_name = {row['name']: row for row in document['tests']}
        by_name['row [reader]']['properties'].append(
            {'name': 'FIXTURES_REQUIRED', 'value': ['input_fixture']})
        by_name['other'].setdefault('properties', []).append(
            {'name': 'FIXTURES_SETUP', 'value': ['input_fixture']})
        output = json.dumps(document).encode()
        names = tuple(by_name)
        with self.assertRaisesRegex(ValueError, 'fixture.*selection'):
            ci_verify.ctest_build_inventory(
                output, build, names, ('row [reader]',), archive_targets=())
        plan = ci_verify.ctest_build_inventory(
            output, build, names, names, archive_targets=())
        self.assertIn('unrelated', plan['buildTargets'])
        self.assertEqual(plan['fixtures']['input_fixture']['setup'], ['other'])

    def receipt_project(self):
        from test_abi_receipt_skips import cmake_quote, receipt_command

        _, build = self.project('Ninja')
        budget = receipt_command(build, 'check_runtime_budget.py',
                                 ['--v16-frozen-receipt', str(build / 'provider.json')],
                                 '--require-receipts')
        budget[budget.index('--candidate') + 1] = str(build / 'unrelated')
        with (build / 'CTestTestfile.cmake').open('a') as source:
            source.write(f'add_test(test_abi_receipt_skips {cmake_quote(sys.executable)})\n')
            source.write(f'add_test(test_abi_receipt_commands {cmake_quote(sys.executable)} '
                         f'{cmake_quote(str(ROOT / "tests/test_abi_receipt_commands.py"))})\n')
            source.write('add_test(test_l4g_runtime_budget ' + ' '.join(map(cmake_quote, budget)) + ')\n')
        return build

    def check_receipt_project(self, build):
        # Run the repository check with a single synthetic provider. Its
        # manifest exists, but its input receipt and compile database do not.
        with mock.patch.object(sys, 'path', [str(ROOT / 'tests'), *sys.path]):
            import test_abi_receipt_commands as commands
        cache = {'CMAKE_HOME_DIRECTORY': str(ROOT), 'PINEFORGE_BUILD_SOURCE_LAYER': 'ON',
                 'PINEFORGE_REQUIRE_ABI_RECEIPTS': 'ON'}
        with mock.patch.object(commands, 'BUILD', build), \
                mock.patch.object(commands, 'read_cache', return_value=cache), \
                mock.patch.object(commands, 'PROVIDERS', {'v16-frozen': {'manifest': build / 'input.txt'}}), \
                mock.patch.object(commands.receipt_tests.PrivateFixtureManifests, 'ROW_PROVIDERS',
                                  {'test_l4g_runtime_budget': ('v16-frozen',)}):
            commands.RepositoryCommands().test_receipt_inputs_in_the_configured_registry()

    def test_receipt_registry_on_a_four_way_selected_build(self):
        build = self.receipt_project()
        check = 'test_abi_receipt_commands'
        names = ('row [reader]', check, 'other', 'test_l4g_runtime_budget', 'test_abi_receipt_skips')
        weights = {name: ci_verify.Decimal(len(names) - i) for i, name in enumerate(names)}
        selected = ci_verify.timed_ctest_partitions(names, 4, weights, set(), jobs=4)[1]
        self.assertEqual(selected, (check,))
        plan = ci_verify.ctest_build_inventory(
            self.inventory(build), build, names, selected, archive_targets=())
        self.assertEqual(plan['targetMap']['test_l4g_runtime_budget'], ['unrelated'])
        self.assertNotIn('unrelated', plan['buildTargets'])
        self.assertNotIn('reader', plan['buildTargets'])
        summary = {
            'ctestShard': {'index': 2, 'count': 4}, 'ctestBuildInventoryAfter': plan,
            'stages': [{'name': 'ctest', 'status': 'running'}],
        }
        (build / 'ci-summary.json').write_text(json.dumps(summary))
        self.check_receipt_project(build)
        summary['stages'][-1]['status'] = 'passed'
        (build / 'ci-summary.json').write_text(json.dumps(summary))
        with self.assertRaisesRegex(ValueError, 'row .*reader.*: .*command'):
            self.check_receipt_project(build)

    def test_full_build_rejects_a_missing_receipt_command(self):
        build = self.receipt_project()
        built = default_runner(['cmake', '--build', str(build)], stream_output=False)
        self.assertEqual(built.returncode, 0, built.stdout.decode())
        tests = check_abi_receipt_skips.registered_tests(build)
        budget = next(row for row in tests if row['name'] == 'test_l4g_runtime_budget')
        self.assertIn('--require-receipts', budget.pop('command'))
        with mock.patch.object(check_abi_receipt_skips, 'registered_tests', return_value=tests), \
                self.assertRaisesRegex(ValueError, 'test_l4g_runtime_budget: .*command'):
            self.check_receipt_project(build)

    def dispatch(self, profile, *, shard=None, **exits):
        temporary = tempfile.TemporaryDirectory(prefix='ci-build-dispatch-')
        self.addCleanup(temporary.cleanup)
        build = Path(temporary.name) / 'build'
        commands = {name: 0 for name in LAB_SHARD_GUARDS}
        commands.update(exits)
        if profile == 'sanitizers' and shard is not None:
            commands.setdefault('ctest_shard_inventory', (
                *(f'public_build_{index}' for index in range(MADE_UP_ROWS)),
                *SHARD_SLOW_FIXTURE_NAMES))
            commands.setdefault('ctest_shard_labelled', SHARD_SLOW_FIXTURE_NAMES)
        elif profile in ('live-sanitizers', 'live-tsan'):
            # A configured executable outside runner/ must never be requested.
            commands.setdefault('ctest_build_outputs', {'suite_only': build / 'tests/suite_only'})
        scripted = Scripted(build, ROOT, profile, **commands)
        code = run_driver(profile, build, scripted,
                          extra=[] if shard is None else ['--ctest-shard', shard])
        return code, load_summary(build), scripted, build

    def test_driver_build_argv_matches_selected_closure_before_running_ctest(self):
        for profile in ('release', 'debug', 'sanitizers', 'native', 'kernel'):
            with self.subTest(profile=profile, shard=None):
                code, summary, _, build_dir = self.dispatch(profile)
                self.assertEqual(code, 0, summary['failures'])
                build = next(stage for stage in summary['stages'] if stage['name'] == 'build')
                self.assertEqual(build['argv'], [
                    'cmake', '--build', str(build_dir.resolve()), '--parallel', '2'])
                self.assertNotIn('ctestBuildInventory', summary)
        for profile, shard in (('sanitizers', '1/2'), ('sanitizers', '2/2'),
                               ('live-sanitizers', None), ('live-tsan', None)):
            with self.subTest(profile=profile, shard=shard):
                # Explicit aliases make the producer pin independent of a row's
                # name. The remaining fixture rows declare same-named producers.
                aliases = {'public_build_0': 'driver_public_producer',
                           'test_live_json': 'driver_json_producer'}
                code, summary, scripted, _ = self.dispatch(
                    profile, shard=shard, ctest_build_target_names=aliases)
                self.assertEqual(code, 0, summary['failures'])
                build = next(stage for stage in summary['stages'] if stage['name'] == 'build')
                self.assertEqual(build['argv'].count('--target'), 1)
                plan = summary['ctestBuildInventory']
                self.assertEqual(build['argv'][build['argv'].index('--target') + 1:],
                                 plan['buildTargets'])
                self.assertEqual(summary['ctestBuildInventoryAfter'], plan)
                results = summary['ctestBuildResults']
                self.assertEqual(sorted(results['ran'] + results['skipped']), plan['selectedNames'])
                expected = set(ci_verify.ARCHIVE_TARGETS)
                expected.update(plan['installTargets'])
                for name in plan['selectedNames']:
                    expected.update(plan['targetMap'][name])
                self.assertEqual(set(plan['buildTargets']), expected)
                # Read the test fixture's input registry, never the produced
                # plan, to pin every row's independently declared producer.
                declared_rows = (scripted.exits['ctest_shard_inventory'] if shard
                                 else scripted._live_registry())
                expected_mapping = {name: [aliases.get(name, name)] for name in declared_rows}
                self.assertEqual(plan['targetMap'], expected_mapping)
                if shard:
                    index = int(shard[0]) - 1
                    expected_selected = sorted(
                        name for name in declared_rows if name not in SHARD_SLOW_FIXTURE_NAMES
                        and int.from_bytes(hashlib.sha256(name.encode('utf-8')).digest(),
                                           'big') % 2 == index)
                    expected_installed = ([] if shard == '2/2' else
                                          ['pineforge', 'pineforge_kernel', 'pineforge_window_plan'])
                else:
                    expected_selected = sorted(declared_rows)
                    expected_installed = [
                        'pineforge', 'pineforge-live', 'pineforge_kernel', 'pineforge_window_plan']
                self.assertEqual(plan['selectedNames'], expected_selected)
                self.assertEqual(plan['installTargets'], expected_installed)
                independent_targets = {'pineforge', 'pineforge_kernel', *expected_installed}
                for name in expected_selected:
                    independent_targets.update(expected_mapping[name])
                self.assertEqual(plan['buildTargets'], sorted(independent_targets))
                stages = stage_names(summary)
                self.assertLess(stages.index('ctest-build-mapping'), stages.index('build'))
                self.assertLess(stages.index('ctest-build-coverage'), stages.index('ctest'))
                self.assertEqual(len(stages), len(set(stages)))
                if shard:
                    self.assertLess(len(plan['selectedNames']), len(plan['registeredNames']))
                    self.assertNotEqual(set(plan['buildTargets']), set(scripted.link_outputs))
                else:
                    # One distinct producer per fixture row, plus install
                    # inputs (which already include both required archives).
                    self.assertEqual(len(plan['buildTargets']),
                                     len(expected_selected) + len(expected_installed))
                    self.assertLess(len(plan['buildTargets']), len(scripted.link_outputs))
                    self.assertFalse(scripted.link_outputs['suite_only'].exists())
                    self.assertLess(stages.index('live-test-inventory-required'), stages.index('build'))

    def test_union_refuses_a_selected_producer_omitted_from_both_build_plans(self):
        summaries = []
        for shard in ('1/2', '2/2'):
            code, summary, _, _ = self.dispatch('sanitizers', shard=shard)
            self.assertEqual(code, 0, summary['failures'])
            summaries.append(summary)
        self.assertIsNone(ci_verify.validate_ctest_shard_union(summaries))
        # This producer and output are declared by dispatch's input fixture,
        # not obtained from the plan whose completeness the validator must check.
        row = 'public_build_0'
        owner = int.from_bytes(hashlib.sha256(row.encode('utf-8')).digest(), 'big') % 2
        changed = json.loads(json.dumps(summaries))
        summary = changed[owner]
        self.assertIn(row, summary['ctestRan'])
        for key in ('ctestBuildInventory', 'ctestBuildInventoryAfter'):
            plan = summary[key]
            self.assertEqual(plan['targetMap'][row], ['public_build_0'])
            plan['buildTargets'].remove('public_build_0')
            self.assertEqual(plan['targetOutputs'].pop('tests/public_build_0'), 'public_build_0')
        build = next(stage for stage in summary['stages'] if stage['name'] == 'build')
        build['argv'].remove('public_build_0')
        self.assertEqual(summary['ctestBuildInventory'], summary['ctestBuildInventoryAfter'])
        self.assertEqual(build['argv'][build['argv'].index('--target') + 1:],
                         summary['ctestBuildInventory']['buildTargets'])
        with self.assertRaisesRegex(
                ValueError, 'selected build targets/inputs differ from shard execution'):
            ci_verify.validate_ctest_shard_union(changed)

    def test_driver_refuses_changed_inputs_missing_outputs_and_wrong_result_names(self):
        for defect in ('command', 'property', 'registry', 'output', 'result'):
            with self.subTest(defect=defect):
                temporary = tempfile.TemporaryDirectory(prefix='ci-build-defect-')
                self.addCleanup(temporary.cleanup)
                build = Path(temporary.name) / 'build'
                control = 'additional_selected_row'
                commands = {name: 0 for name in LAB_SHARD_GUARDS}
                scripted = Scripted(build, ROOT, 'live-sanitizers',
                                    ctest_registered_names=(control,),
                                    ctest_build_omit_output=control if defect == 'output' else None,
                                    **commands)
                built = False

                def runner(argv, **kwargs):
                    nonlocal built
                    result = scripted(argv, **kwargs)
                    if argv[0] == 'cmake' and '--build' in argv:
                        built = True
                    if built and argv[0] == 'ctest' and '--show-only=json-v1' in argv:
                        document = json.loads(result.stdout)
                        row = next(row for row in document['tests'] if row['name'] == control)
                        if defect == 'command':
                            row['command'].append('--changed-input')
                        elif defect == 'property':
                            row['properties'] = [{'name': 'PROCESSORS', 'value': 2}]
                        elif defect == 'registry':
                            document['tests'].remove(row)
                        return Completed(result.returncode, json.dumps(document).encode())
                    if (defect == 'result' and argv[0] == 'ctest'
                            and '-N' not in argv and '--show-only=json-v1' not in argv
                            and '--help' not in argv):
                        return Completed(result.returncode,
                                         result.stdout.replace(control.encode(), b'wrong-result-name'))
                    return result

                code = main(['live-sanitizers', '--build-dir', str(build), '--jobs', '2'],
                            runner=runner, stream_output=False)
                summary = load_summary(build)
                self.assertEqual(code, 1, summary)
                self.assertIn('ctest-build-accounting' if defect == 'result'
                              else 'ctest-build-coverage', failure_stages(summary))
                self.assertEqual('ctest' in scripted.names(), defect == 'result')

    def test_disk_telemetry_retains_failed_observations_and_actual_intervals(self):
        with tempfile.TemporaryDirectory(prefix='ci-disk-observer-') as temporary:
            cfg = ci_verify.build_config(['sanitizers', '--build-dir', temporary])
            driver = ci_verify.Driver(cfg)
            driver.logs.mkdir()
            usage = mock.Mock(total=1000, used=900, free=100)
            finish = mock.Mock(total=1000, used=950, free=50)
            with mock.patch('ci_verify.threading.Thread'), mock.patch(
                    'ci_verify.shutil.disk_usage',
                    side_effect=[usage, OSError('observation unavailable'), finish]):
                driver.start_disk_telemetry()
                driver.sample_disk('interval')
                driver.finish_disk_telemetry()
            telemetry = driver.summary['diskTelemetry']
            self.assertFalse(telemetry['observationsComplete'])
            self.assertEqual(telemetry['sampleCount'], 3)
            self.assertEqual(telemetry['sampledMinimum']['freeBytes'], 50)
            self.assertEqual(telemetry['finish']['freeBytes'], 50)
            self.assertGreaterEqual(telemetry['largestIntervalSeconds'], 0)
            samples = [json.loads(line) for line in
                       (driver.logs / 'disk-telemetry.log').read_text().splitlines()]
            self.assertEqual(samples[1]['error'], 'observation unavailable')


class RunnerSanitizerCoverage(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name)
        self.source = root / 'source'
        self.build_dir = root / 'build'
        (self.source / 'runner').mkdir(parents=True)
        self.build_dir.mkdir()
        self.commands = []
        for suffix in ('.c', '.cc', '.cpp', '.cxx'):
            unit = self.source / 'runner' / ('fixture' + suffix)
            unit.write_text('int coverage_fixture;\n')
            self.commands.append(self.command(unit))

    def command(self, unit: Path) -> dict:
        output = f'runner/CMakeFiles/coverage.dir/{unit.name}.o'
        return {'directory': str(self.build_dir), 'file': str(unit), 'output': output,
                'arguments': ['c++', SANITIZER_FLAG, '-fno-omit-frame-pointer',
                              '-o', output, '-c', str(unit)]}

    def coverage(self, commands: list[dict]) -> list[str]:
        (self.build_dir / 'compile_commands.json').write_text(json.dumps(commands))
        return ci_verify.runner_sanitizer_coverage(self.build_dir, self.source)

    def test_all_c_and_cxx_suffixes_require_compile_commands(self):
        self.assertEqual(len(self.coverage(self.commands)), len(self.commands))
        for command in self.commands:
            with self.subTest(unit=command['file']):
                without_unit = [entry for entry in self.commands if entry is not command]
                with self.assertRaisesRegex(RuntimeError, re.escape(Path(command['file']).name)):
                    self.coverage(without_unit)

    def test_out_of_tree_units_are_instrumented_and_reported(self):
        generated = self.build_dir / 'generated.cc'
        generated.write_text('int generated_fixture;\n')
        command = self.command(generated)
        coverage = self.coverage([*self.commands, command])
        self.assertIn(f'coverage: {generated.resolve()} (outside source tree)', coverage)
        command['arguments'].remove(SANITIZER_FLAG)
        with self.assertRaisesRegex(RuntimeError, 'outside source tree'):
            self.coverage([*self.commands, command])

    def test_sanitizer_and_frame_pointer_opt_out_flags_are_rejected(self):
        for flag in ('-fno-sanitize=address', '-fno-sanitize=undefined',
                     '-fno-sanitize=all', '-fomit-frame-pointer'):
            with self.subTest(flag=flag):
                command = dict(self.commands[0])
                command['arguments'] = [*command['arguments'], flag]
                with self.assertRaisesRegex(RuntimeError, 'lacks ASan/UBSan/frame pointers'):
                    self.coverage([command, *self.commands[1:]])


class RuntimeBudgetLanes(unittest.TestCase):
    """Every Release lane of the CI build matrix runs the relative runtime gate.

    A Release configure whose environment sets
    PINEFORGE_RUNTIME_BUDGET_CANDIDATE_ONLY=1 registers test_l4g_runtime_budget
    --candidate-only: one correctness sample, no ratio. A40 rev 6 set it for the
    hosted macOS lane because wall clock was no stable timing host there; since
    A40 rev 7 (lane Q9) the gated sample is process CPU time, and no lane is
    exempt. Setting it again is the escape for a runner whose CPU accounting is
    unusable, and needs its reason in ci.yml, in docs/ci.md and here.
    """
    WORKFLOW = ROOT / '.github/workflows/ci.yml'
    SETTING = re.compile(r'^\s*PINEFORGE_RUNTIME_BUDGET_CANDIDATE_ONLY:(.*)$', re.MULTILINE)

    def test_no_ci_lane_registers_the_runtime_budget_candidate_only(self):
        values = [value.strip().strip('\'"')
                  for value in self.SETTING.findall(self.WORKFLOW.read_text())]
        self.assertEqual([value for value in values if value != '0'], [],
                         'a ci.yml job sets PINEFORGE_RUNTIME_BUDGET_CANDIDATE_ONLY to other than '
                         '0, so a Release lane registers test_l4g_runtime_budget --candidate-only')

    def test_the_escape_the_workflow_names_still_reaches_the_row(self):
        # The ci.yml comment offers the variable as the escape; it only is one
        # while the row's registration still reads it.
        self.assertRegex((ROOT / 'tests/CMakeLists.txt').read_text(),
                         r'"\$ENV\{PINEFORGE_RUNTIME_BUDGET_CANDIDATE_ONLY\}" STREQUAL "1"')


class CopyCacheIdentity(unittest.TestCase):
    def test_copy_cache_includes_version_source_and_launchers(self):
        self.assertIn('PINEFORGE_VERSION_SOURCE', COPY_CACHE)
        self.assertIn('CMAKE_C_COMPILER_LAUNCHER', COPY_CACHE)
        self.assertIn('CMAKE_CXX_COMPILER_LAUNCHER', COPY_CACHE)

    def test_receipt_mismatch_on_version_source(self):
        compiler = {'target': 't', 'sha256': 'abc', 'version': 'cc'}
        receipt = {
            'schemaVersion': 'pineforge-settlement-abi-base/v1',
            'commit': BASE_COMMIT,
            'tree': BASE_TREE,
            'compiler': compiler,
            'copiedCurrentCache': {'PINEFORGE_VERSION_SOURCE': 'AUTO'},
        }
        with self.assertRaisesRegex(RuntimeError, 'version-source/launcher'):
            receipt_matches_current(receipt, {'PINEFORGE_VERSION_SOURCE': 'FILE'}, compiler)

    def test_receipt_match_on_identical_identity(self):
        compiler = {'target': 't', 'sha256': 'abc', 'version': 'cc'}
        cache = {'PINEFORGE_VERSION_SOURCE': 'FILE', 'CMAKE_CXX_COMPILER_LAUNCHER': '/ccache'}
        receipt = {
            'schemaVersion': 'pineforge-settlement-abi-base/v1',
            'commit': BASE_COMMIT,
            'tree': BASE_TREE,
            'compiler': compiler,
            'copiedCurrentCache': copied_cache(cache),
        }
        receipt_matches_current(receipt, cache, compiler)


class HistoricalProviderPinTable(unittest.TestCase):
    """The provider pin table itself -- no archive is read, so both worlds run it.

    R2-F11: the replaced skip keyed the whole class on a directory probe, which
    also silenced assertions that need no private data. The pins below hold in
    the fixture-absent tree exactly as in the overlay one; only the closure
    digests and the authentication controls are gated (on the overlay flag, in
    HistoricalProviderPins).
    """

    def test_all_historical_roles_pin_their_own_engine_epoch(self):
        self.assertEqual({role: provider['engine_epoch'] for role, provider in PROVIDERS.items()}, {
            'e60': 'engine_script_run_v13', '0e': 'engine_script_run_v13',
            'v13': 'engine_script_run_v13', 'v14': 'engine_script_run_v14',
            'v15-frozen': 'engine_script_run_v15',
            'v16-frozen': 'engine_script_run_v16',
            'v18-frozen': 'engine_script_run_v18',
        })

    def test_each_host_provider_pins_commit_tree_and_closure_paths(self):
        for role, commit, tree, host, output in (
                ('v14', V14_COMMIT, V14_TREE, 'host-f736676', 'native-abi-v14'),
                ('v15-frozen', V15_FROZEN_COMMIT, V15_FROZEN_TREE, 'host-e7cdf05',
                 'native-abi-v15-frozen'),
                ('v16-frozen', V16_FROZEN_COMMIT, V16_FROZEN_TREE, 'host-ab9714b',
                 'native-abi-v16-frozen'),
                ('v18-frozen', V18_FROZEN_COMMIT, V18_FROZEN_TREE, 'host-fc7aad6',
                 'native-abi-v18-frozen')):
            with self.subTest(role=role):
                provider = PROVIDERS[role]
                self.assertEqual(provider['commit'], commit)
                self.assertEqual(provider['tree'], tree)
                self.assertEqual(provider['manifest'],
                                 ROOT / 'tests/fixtures/native_cpp_abi' / host / 'manifest.json')
                self.assertEqual(provider['default_output'], output)
                self.assertEqual(provider['headers_name'], 'headers.tar')


# The overlay FLAG, not a directory probe, decides whether the host-* header
# closures are here (R2-F11): under the campaign a tree that carries the files
# but runs without the flag is the absent world's job, and one that runs with
# the flag must fail loudly if the closures are missing rather than skip.
requires_private_closures = unittest.skipUnless(
    ci_verify.private_fixtures_overlay(),
    'private fixtures not present: the host-* header closures are '
    'moved out of the public tree (tests/private_fixture_rows.txt)')


@requires_private_closures
class HistoricalProviderPins(unittest.TestCase):
    def test_v18_frozen_preparation_uses_the_fc7aad6_header_closure(self):
        provider = PROVIDERS['v18-frozen']
        self.assertEqual(provider['commit'], V18_FROZEN_COMMIT)
        self.assertEqual(provider['tree'], V18_FROZEN_TREE)
        self.assertEqual(provider['manifest'],
                         ROOT / 'tests/fixtures/native_cpp_abi/host-fc7aad6/manifest.json')
        self.assertEqual(provider['default_output'], 'native-abi-v18-frozen')
        self.assertEqual(provider['headers_name'], 'headers.tar')
        archive = provider['manifest'].parent / provider['headers_name']
        self.assertEqual(identity(archive)['sha256'],
                         '91f93ac68ff072b2e1977fe748a29f2ae47901fb76e13461d90b91b66229de1b')

    def test_v16_frozen_preparation_uses_the_ab9714b_header_closure(self):
        provider = PROVIDERS['v16-frozen']
        self.assertEqual(provider['commit'], V16_FROZEN_COMMIT)
        self.assertEqual(provider['tree'], V16_FROZEN_TREE)
        self.assertEqual(provider['manifest'],
                         ROOT / 'tests/fixtures/native_cpp_abi/host-ab9714b/manifest.json')
        self.assertEqual(provider['default_output'], 'native-abi-v16-frozen')
        self.assertEqual(provider['headers_name'], 'headers.tar')
        archive = provider['manifest'].parent / provider['headers_name']
        self.assertEqual(identity(archive)['sha256'],
                         '1a1ab85239ce1bca9022f879ecc0e88c2ee0af719c74cdfe9d8e9d5aaada8d98')

    def test_v15_frozen_preparation_uses_the_e7cdf052_header_closure(self):
        provider = PROVIDERS['v15-frozen']
        self.assertEqual(provider['commit'], V15_FROZEN_COMMIT)
        self.assertEqual(provider['tree'], V15_FROZEN_TREE)
        self.assertEqual(provider['manifest'],
                         ROOT / 'tests/fixtures/native_cpp_abi/host-e7cdf05/manifest.json')
        self.assertEqual(provider['default_output'], 'native-abi-v15-frozen')
        self.assertEqual(provider['headers_name'], 'headers.tar')
        archive = provider['manifest'].parent / provider['headers_name']
        self.assertEqual(identity(archive)['sha256'],
                         '189a0e99ff60f7c9284243117fe501ebf9a9fb6269c787dad35957d0ca7a6ed3')

    def test_v14_preparation_uses_the_frozen_f736676_header_closure(self):
        provider = PROVIDERS['v14']
        self.assertEqual(provider['commit'], V14_COMMIT)
        self.assertEqual(provider['tree'], V14_TREE)
        self.assertEqual(provider['manifest'],
                         ROOT / 'tests/fixtures/native_cpp_abi/host-f736676/manifest.json')
        self.assertEqual(provider['default_output'], 'native-abi-v14')
        self.assertEqual(provider['headers_name'], 'headers.tar')
        archive = provider['manifest'].parent / provider['headers_name']
        self.assertEqual(identity(archive)['sha256'],
                         '37e9340e0a985db118006e7e3b265e0191445285ce5e8fd8fc77f1578275e28e')

    def test_host_provider_epoch_matches_its_authenticated_header_owner(self):
        for role in ('v13', 'v14', 'v15-frozen', 'v16-frozen', 'v18-frozen'):
            provider = PROVIDERS[role]
            with self.subTest(role=role), tempfile.TemporaryDirectory() as temporary:
                source = Path(temporary) / 'headers'
                extract_tar((provider['manifest'].parent / provider['headers_name']).read_bytes(), source)
                authenticate_headers(source, provider['manifest'],
                                     commit=provider['commit'], tree=provider['tree'])
                epochs = set(re.findall(r'inline namespace (engine_script_run_v\d+)',
                                        (source / 'include/pineforge/engine.hpp').read_text()))
                self.assertEqual(epochs, {provider['engine_epoch']})

    def test_v14_header_authentication_rejects_changed_missing_and_extra_files(self):
        provider = PROVIDERS['v14']
        raw = (provider['manifest'].parent / provider['headers_name']).read_bytes()
        for mutation in ('changed', 'missing', 'extra'):
            with self.subTest(mutation=mutation), tempfile.TemporaryDirectory() as temporary:
                source = Path(temporary) / 'headers'
                extract_tar(raw, source)
                header = source / 'include/pineforge/native_host.hpp'
                if mutation == 'changed':
                    header.write_bytes(header.read_bytes() + b'\n// changed\n')
                    message = 'header bytes differ'
                elif mutation == 'missing':
                    header.unlink()
                    message = 'header closure differs'
                else:
                    (source / 'include/pineforge/untracked.hpp').write_text('// extra\n')
                    message = 'header closure differs'
                with self.assertRaisesRegex(RuntimeError, message):
                    authenticate_headers(source, provider['manifest'],
                                         commit=V14_COMMIT, tree=V14_TREE)

    def test_v14_header_authentication_rejects_wrong_commit_or_tree(self):
        provider = PROVIDERS['v14']
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary) / 'headers'
            extract_tar((provider['manifest'].parent / provider['headers_name']).read_bytes(), source)
            for commit, tree in ((V13_COMMIT, V14_TREE), (V14_COMMIT, V13_TREE)):
                with self.subTest(commit=commit, tree=tree):
                    with self.assertRaisesRegex(RuntimeError, 'header pin changed'):
                        authenticate_headers(source, provider['manifest'], commit=commit, tree=tree)


class CAbiRuntimeInventory(unittest.TestCase):
    def test_public_and_runtime_export_counts_are_exact(self):
        from check_c_abi_runtime import (
            EXPECTED_PUBLIC_DECLARATIONS,
            EXPECTED_RUNTIME,
            EXPECTED_RUNTIME_IMPLEMENTATIONS,
            RUNTIME_HEADERS,
            _pf_api_names,
        )
        # The public count is read the way the script reads it: pineforge.h
        # plus the five additive v1 headers.
        header = [name for relative in RUNTIME_HEADERS
                  for name in _pf_api_names(ROOT / 'include/pineforge' / relative)]
        runtime = _pf_api_names(ROOT / 'src/c_abi.cpp')
        # Source rows: pineforge.h 131 + observer 3 + window 3 + sink 6 + plan 3 + bars from CSV 1;
        # 127 c_abi.cpp definitions and twenty generated declarations.
        # expectation corrected: 127 -> 128 and 107 -> 108, because the runtime
        # adds the export strategy_set_scratch_live_order_ids_limit_v1.
        # expectation corrected: 128 -> 129 and 108 -> 109, because the runtime
        # also exports pf_ta_lookback_limit_set_checked.
        # expectation corrected: 129 -> 130 and 109 -> 110, because the runtime
        # also exports strategy_set_syminfo_tick_table (#1189).
        # expectation corrected: 130 -> 131 and 110 -> 111, because the runtime
        # also exports strategy_closed_trade_entry_comment (#1207).
        # expectation corrected: 131 -> 132 and 111 -> 112, because the runtime
        # also exports strategy_set_aux_security_finer_feed (#1339).
        # The runtime supplies the totals setter and the live calculation.
        # "If it stays, its three inventories and the header text stay with it."
        # The counts include strategy_add_syminfo_session_correction and _holiday.
        # expectation corrected: 136 -> 137 and 116 -> 117, because memory_plan.h
        # declares strategy_memory_plan_v1: "The runtime supplies the definition."
        # expectation corrected: 137 -> 138 and 117 -> 118, because pineforge.h
        # declares strategy_write_run_warnings_v1: "Hands the text of
        # #strategy_get_run_warnings to write in pieces of any size".
        # expectation corrected: 138 -> 140 and 118 -> 120, because pineforge.h
        # declares two more setters beside the one of maps: "Set this module's
        # array-element creation policy" and "Set this module's matrix-element
        # creation policy".
        # expectation corrected: 140 -> 141 and 120 -> 121, because pineforge.h
        # declares strategy_set_aux_security_feed_borrowed_v1: "Install the feed of
        # #strategy_set_aux_security_feed without copying it."
        # expectation corrected: 141 -> 142 and 121 -> 122, because bar_csv.h
        # declares pf_bar_csv_read_v1: "The runtime supplies the definition."
        # expectation corrected: 142 -> 143 and 122 -> 123, because report_sink.h
        # declares pf_report_rows_take_v1: "Lines of a report file, and their rows as JSON text."
        # expectation corrected: 143 -> 144 and 123 -> 124, because pineforge.h
        # declares strategy_set_currency_rate_series: "Install the rates of one
        # pair of currencies".
        # expectation corrected: 144 -> 145 and 124 -> 125, because pineforge.h
        # declares strategy_set_chart_bars: "Copy the chart's own bars for a run
        # whose input is finer than the chart."
        # expectation corrected: 145 -> 147 and 125 -> 127, because memory_plan.h
        # declares pf_heap_files_v1 and pf_heap_files_own_limit_v1: "its heap can
        # go into files and the run goes on".
        self.assertEqual(EXPECTED_PUBLIC_DECLARATIONS, 147)
        self.assertEqual(EXPECTED_RUNTIME_IMPLEMENTATIONS, 127)
        self.assertEqual(len(EXPECTED_RUNTIME), EXPECTED_RUNTIME_IMPLEMENTATIONS)
        self.assertEqual(len(header), EXPECTED_PUBLIC_DECLARATIONS)
        self.assertEqual(len(header), len(set(header)))
        self.assertEqual(len(runtime), EXPECTED_RUNTIME_IMPLEMENTATIONS)
        self.assertEqual(set(runtime), EXPECTED_RUNTIME)
        self.assertIn('pf_report_cache_stats', header)
        self.assertIn('pf_report_cache_stats', runtime)
        self.assertIn('strategy_configure_native_fx_curve_v1', header)
        self.assertIn('strategy_configure_native_fx_curve_v1', runtime)
        self.assertIn('strategy_configure_native_fx_curve_ext_v1', header)
        self.assertIn('strategy_configure_native_fx_curve_ext_v1', runtime)
        self.assertIn('strategy_set_account_currency_fx_scalar', header)
        self.assertIn('strategy_set_account_currency_fx_scalar', runtime)
        self.assertIn('strategy_set_currency_rate_series', header)
        self.assertIn('strategy_set_currency_rate_series', runtime)
        for name in ('strategy_set_report_sink_fd_v1',
                     'strategy_report_sink_summary_v1',
                     'strategy_report_sink_diagnostics_v1',
                     'strategy_require_report_scratch_arena_v1',
                     'strategy_release_run_results_v1', 'strategy_write_run_warnings_v1',
                     'strategy_set_scratch_tables_v1',
                     'strategy_set_scratch_live_order_ids_limit_v1',
                     'strategy_set_cache_policy_v1', 'strategy_memory_plan_v1', 'pf_bar_csv_read_v1',
                     'pf_report_rows_take_v1', 'pf_heap_files_v1', 'pf_heap_files_own_limit_v1',
                     'strategy_stream_engine_layout_version',
                     'pf_output_series_limit_set_checked',
                     'pf_output_series_limit_failure',
                     'pf_ta_lookback_limit_set_checked',
                     'pf_run_abort_install_sigterm_v1',
                     'pf_run_abort_requested_v1',
                     'pf_run_abort_restore_sigterm_v1',
                     'strategy_set_symbol_feed', 'strategy_set_symbol_feed_borrowed_v1',
                     'strategy_set_aux_security_feed_borrowed_v1',
                     'strategy_set_symbol_feed_column',
                     'strategy_set_symbol_facts', 'strategy_set_recorded_series',
                     'strategy_set_chart_bars'):
            self.assertIn(name, header)
            self.assertIn(name, runtime)
        # Generated, only by a script declaring use_bar_magnifier = true.
        self.assertIn('strategy_declares_bar_magnifier', header)
        self.assertNotIn('strategy_declares_bar_magnifier', runtime)
        for name in ('strategy_capabilities_api_version', 'strategy_capabilities_receipt'):
            self.assertIn(name, header)
            self.assertNotIn(name, runtime)

    def test_historical_only_setters_say_a_stream_refuses_them(self):
        from check_c_abi_runtime import (
            HISTORICAL_ONLY_PHRASE,
            HISTORICAL_ONLY_RUNTIME,
            _historical_only_undocumented,
        )
        text = (ROOT / 'include/pineforge/pineforge.h').read_text(encoding='utf-8')
        self.assertEqual(_historical_only_undocumented(text), [])
        self.assertIn('strategy_set_symbol_feed', HISTORICAL_ONLY_RUNTIME)
        # Mutation: the phrase dropped from one setter's own doc comment is named.
        head, _, tail = text.partition('PF_API int strategy_set_recorded_series(')
        cut = head.rsplit(HISTORICAL_ONLY_PHRASE, 1)
        mutated = cut[0] + 'stream_begin() accepts it' + cut[1] \
            + 'PF_API int strategy_set_recorded_series(' + tail
        self.assertEqual(_historical_only_undocumented(mutated),
                         ['strategy_set_recorded_series'])


class ReceiptReuse(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.root = Path(self.temporary.name)
        self.build = self.root / 'build'
        self.output = self.build / 'settlement-abi-base'
        self.cxx = shutil.which('c++') or '/usr/bin/c++'
        self.output.mkdir(parents=True)
        (self.output / 'sentinel').write_text('keep\n')

    def tearDown(self):
        self.temporary.cleanup()

    def seed(self, *, version='FILE', corrupt=False, receipt=True, prior=False, provider=None):
        pin = PROVIDERS[provider or ('0e' if prior else 'e60')]
        archive = self.output / 'build' / 'lib' / 'libpineforge.a'
        headers = self.output / pin['headers_name']
        generated = self.output / 'build' / 'include' / 'pineforge' / 'version.h'
        archive.parent.mkdir(parents=True, exist_ok=True)
        generated.parent.mkdir(parents=True, exist_ok=True)
        archive.write_bytes(b'!<arch>\nbase\n')
        headers.write_bytes(b'headers')
        generated.write_text('version\n')
        write_cache(self.build / 'CMakeCache.txt', {
            'CMAKE_CXX_COMPILER': self.cxx,
            'PINEFORGE_VERSION_SOURCE': 'FILE',
            'CMAKE_BUILD_TYPE': 'Release',
        })
        if not receipt:
            return
        current = copied_cache(read_cache_for_test(self.build / 'CMakeCache.txt'))
        payload = {
            'schemaVersion': 'pineforge-settlement-abi-base/v1',
            'commit': pin['commit'],
            'tree': pin['tree'],
            'archive': 'build/lib/libpineforge.a',
            'archiveSha256': identity(archive)['sha256'],
            'headers': headers.name,
            'headersSha256': identity(headers)['sha256'],
            'generatedInclude': 'build/include',
            'generatedHeaderSha256': identity(generated)['sha256'],
            'compiler': compiler_identity(self.cxx),
            'copiedCurrentCache': dict(current),
        }
        if version != 'FILE':
            payload['copiedCurrentCache']['PINEFORGE_VERSION_SOURCE'] = version
        if corrupt:
            payload['archiveSha256'] = '0' * 64
        (self.output / 'receipt.json').write_text(json.dumps(payload) + '\n')

    def test_matching_receipt_is_reused(self):
        self.seed()
        receipt = reusable_prepared_base(self.output, self.build)
        self.assertEqual(receipt['commit'], BASE_COMMIT)
        self.assertTrue((self.output / 'sentinel').is_file())

    def test_mismatch_refuses_without_deletion(self):
        self.seed(version='AUTO')
        with self.assertRaisesRegex(RuntimeError, 'fresh --build-dir'):
            reusable_prepared_base(self.output, self.build)
        self.assertTrue((self.output / 'sentinel').is_file())
        self.assertTrue((self.output / 'receipt.json').is_file())

    def test_missing_receipt_refuses_without_deletion(self):
        self.seed(receipt=False)
        with self.assertRaisesRegex(RuntimeError, 'fresh --build-dir'):
            reusable_prepared_base(self.output, self.build)
        self.assertTrue((self.output / 'sentinel').is_file())

    def test_corrupt_archive_hash_refuses_without_deletion(self):
        self.seed(corrupt=True)
        with self.assertRaisesRegex(RuntimeError, 'fresh --build-dir'):
            reusable_prepared_base(self.output, self.build)
        self.assertTrue((self.output / 'sentinel').is_file())

    def test_prior_reuse_pins_its_own_commit_and_tree(self):
        self.seed(prior=True)
        receipt = reusable_prepared_base(self.output, self.build, commit=PRIOR_COMMIT, tree=PRIOR_TREE)
        self.assertEqual(receipt['commit'], PRIOR_COMMIT)
        with self.assertRaisesRegex(RuntimeError, 'does not pin e60 R2'):
            reusable_prepared_base(self.output, self.build)
        with self.assertRaisesRegex(RuntimeError, 'does not pin 0e18690'):
            reusable_prepared_base(self.output, self.build, commit=PRIOR_COMMIT, tree=BASE_TREE)
        self.assertTrue((self.output / 'sentinel').is_file())

    def test_prior_reuse_also_refuses_version_source_mismatch(self):
        self.seed(prior=True, version='AUTO')
        with self.assertRaisesRegex(RuntimeError, 'fresh --build-dir'):
            reusable_prepared_base(self.output, self.build, commit=PRIOR_COMMIT, tree=PRIOR_TREE)
        self.assertTrue((self.output / 'sentinel').is_file())

    def test_v14_reuse_pins_its_own_commit_and_tree(self):
        self.seed(provider='v14')
        receipt = reusable_prepared_base(self.output, self.build, commit=V14_COMMIT, tree=V14_TREE)
        self.assertEqual(receipt['commit'], V14_COMMIT)
        self.assertEqual(receipt['headers'], 'headers.tar')
        for commit, tree in ((V13_COMMIT, V14_TREE), (V14_COMMIT, V13_TREE)):
            with self.subTest(commit=commit, tree=tree):
                with self.assertRaisesRegex(RuntimeError, 'does not pin'):
                    reusable_prepared_base(self.output, self.build, commit=commit, tree=tree)
        self.assertTrue((self.output / 'sentinel').is_file())

    def test_v14_reuse_refuses_changed_header_or_generated_header_bytes(self):
        for relative in ('headers.tar', 'build/include/pineforge/version.h'):
            with self.subTest(relative=relative):
                self.seed(provider='v14')
                (self.output / relative).write_bytes(b'changed')
                with self.assertRaisesRegex(RuntimeError, 'fresh --build-dir'):
                    reusable_prepared_base(self.output, self.build, commit=V14_COMMIT, tree=V14_TREE)
                self.assertTrue((self.output / 'sentinel').is_file())


def read_cache_for_test(path: Path) -> dict[str, str]:
    from prepare_settlement_cpp_abi_base import read_cache
    return read_cache(path)


class GitObjectDiscovery(unittest.TestCase):
    def test_real_object_lookup_uses_the_supplied_repository(self):
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary)
            def git(*args):
                result = default_runner(['git', '-C', temporary, *args], stream_output=False)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                return result.stdout.decode().strip()
            git('init', '--quiet')
            self.assertFalse(ci_verify.pinned_object_present(source, default_runner, '0' * 40))
            git('-c', 'user.name=CI fixture', '-c', 'user.email=ci@example.invalid',
                '-c', 'commit.gpgsign=false', 'commit', '--quiet', '--allow-empty', '-m', 'fixture')
            commit = git('rev-parse', 'HEAD')
            self.assertTrue(ci_verify.pinned_object_present(source, default_runner, commit))
            self.assertFalse(ci_verify.pinned_object_present(source, default_runner, BASE_COMMIT))

    def test_scripted_inventory_does_not_read_ambient_git_history(self):
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary)  # deliberately not a Git repository
            scripted = Scripted(source / 'build', source)
            for commit in (BASE_COMMIT, PRIOR_COMMIT, V13_COMMIT, V14_COMMIT,
                           V15_FROZEN_COMMIT, V16_FROZEN_COMMIT, V18_FROZEN_COMMIT):
                self.assertTrue(ci_verify.pinned_object_present(source, scripted, commit))
            self.assertFalse(ci_verify.pinned_object_present(source, scripted, '0' * 40))


class DriverOrderingAndAggregation(unittest.TestCase):
    def test_configure_binds_invoking_python_without_resolving_venv_path(self):
        with tempfile.TemporaryDirectory() as temporary:
            entry = Path(temporary) / 'venv' / 'bin' / 'python'
            entry.parent.mkdir(parents=True)
            entry.symlink_to(sys.executable)
            with mock.patch.object(ci_verify.sys, 'executable', str(entry)):
                cfg = ci_verify.build_config(['release', '--build-dir', str(Path(temporary) / 'build')])
                definitions = cmake_cache_definitions(cfg)
                self.assertEqual(definitions.get('Python3_EXECUTABLE'), str(entry))
                self.assertNotEqual(definitions['Python3_EXECUTABLE'], str(entry.resolve()))

    def test_different_configured_python_refuses_before_build(self):
        code, summary, scripted, _ = self.run_profile(cache_python='/not-the-invoking-python')
        self.assertEqual(code, 1)
        self.assertIn('profile-options', failure_stages(summary))
        self.assertNotIn('build', scripted.names())
        self.assertIn('Python3_EXECUTABLE', summary['failures'][0]['error'])

    def test_empty_inventory_fails_real_ctest_without_hiding_package_checks(self):
        code, summary, scripted, build_dir = self.run_profile(actual_empty_ctest=True)
        self.assertEqual(code, 1)
        self.assertIn('ctest', failure_stages(summary))
        self.assertIn('install', scripted.names())
        self.assertIn('smoke-version', scripted.names())
        self.assertIn('No tests were found', (build_dir / 'ci-logs/ctest.log').read_text())
        ctest = next(argv for argv in scripted.calls if argv[0] == 'ctest' and '--test-dir' in argv)
        self.assertIn('--no-tests=error', ctest)

    def test_real_empty_ctest_default_succeeds_but_strict_fails(self):
        with tempfile.TemporaryDirectory() as temporary:
            (Path(temporary) / 'CTestTestfile.cmake').write_text('# deliberately empty inventory\n')
            argv = ['ctest', '--test-dir', temporary]
            default = default_runner(argv, stream_output=False)
            strict = default_runner([*argv, '--no-tests=error'], stream_output=False)
        self.assertEqual(default.returncode, 0, default.stdout)
        self.assertNotEqual(strict.returncode, 0)
        self.assertIn(b'No tests were found', default.stdout + default.stderr)
        self.assertIn(b'No tests were found', strict.stdout + strict.stderr)

    def test_local_ccache_uses_content_identity(self):
        seen = []
        def runner(argv, **kwargs):
            seen.append(kwargs["extra_env"])
            return Completed(0)
        with tempfile.TemporaryDirectory() as temporary:
            cfg = ci_verify.build_config(
                ["release", "--build-dir", temporary, "--ccache"], runner=runner,
                stream_output=False, which=lambda name: "/usr/bin/" + name)
            driver = ci_verify.Driver(cfg)
            driver.invoke("probe", ["compile"], extra_env={"PRESERVED_SETTING": "yes"})
        self.assertEqual(seen, [{"PRESERVED_SETTING": "yes", "CCACHE_COMPILERCHECK": "content"}])

    def test_runner_type_error_is_not_retried(self):
        calls = []
        def failing_runner(argv, **kwargs):
            calls.append(argv)
            raise TypeError("runner failure after dispatch")
        with self.assertRaisesRegex(TypeError, "after dispatch"):
            ci_verify.call_runner(failing_runner, ["build-once"])
        self.assertEqual(calls, [["build-once"]])

    def run_profile(self, profile='release', extra=None, **exits):
        return DriverOrderingAndAggregation.run_scripted(self, profile, extra, **exits)

    def run_scripted(self, profile, extra=None, **exits):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        build_dir = Path(temporary.name) / 'build'
        scripted = Scripted(build_dir, ROOT, profile, **exits)
        code = run_driver(profile, build_dir, scripted, extra=extra)
        summary = load_summary(build_dir)
        return code, summary, scripted, build_dir

    def test_stage_timings_match_summary(self):
        from io import StringIO
        from itertools import count

        with tempfile.TemporaryDirectory() as temporary:
            build = Path(temporary) / 'build'
            scripted = Scripted(build, ROOT, configure=23)
            with mock.patch('sys.stdout', new_callable=StringIO) as output, \
                    mock.patch('ci_verify.time', wraps=ci_verify.time) as clock:
                clock.monotonic.side_effect = count(step=0.25)
                code = main(['release', '--build-dir', str(build), '--ctest-shard', '2/2'],
                            runner=scripted)
            stages = load_summary(build)['stages']

        self.assertEqual(code, 1)
        self.assertEqual(stages[-1]['exitCode'], 23)
        lines = output.getvalue().splitlines()
        rows = []
        for stage in stages:
            name = stage['name']
            rc = '-' if stage['exitCode'] is None else str(stage['exitCode'])
            for key in ('started', 'ended'):
                self.assertRegex(stage[key], r'^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ$', name)
            self.assertEqual(stage['seconds'], 0.25, name)
            self.assertIn(f"ci_verify: {name}: start {stage['started']}", lines)
            self.assertIn(f"ci_verify: {name}: end {stage['ended']} rc={rc} seconds=0.250", lines)
            rows.append([name, rc, '0.250'])
        fields = [line.split() for line in lines]
        header = ['stage', 'rc', 'seconds']
        self.assertEqual(fields.count(header), 1)
        self.assertEqual(fields[fields.index(header) + 1:-1], rows)
        self.assertEqual(fields[-1][0], 'total')
        self.assertGreater(float(fields[-1][1]), sum(stage['seconds'] for stage in stages))

    def test_report_closes_with_ran_failed_and_skipped_tests(self):
        from io import StringIO

        failing = (b'  1/5 Test  #1: a ........***Skipped   0.01 sec\n\n'
                   b'60% tests passed, 2 tests failed out of 5\n\n'
                   b'The following tests did not run:\n\t  1 - a (Skipped)\n\n'
                   b'The following tests FAILED:\n\t  2 - b (Failed)\n\t  3 - c (Not Run)\n')
        for name, commands, expected in (
                ('failed and skipped', {'ctest': 8, 'ctest_raw': failing},
                 'tests: ran 3, failed 2, skipped 1'),
                ('no closing summary', {'ctest': 8, 'ctest_raw': b'stopped early\n'},
                 'tests: not counted'),
                ('build failed first', {'configure': 23}, 'tests: not run')):
            with self.subTest(case=name), tempfile.TemporaryDirectory() as temporary:
                build = Path(temporary) / 'build'
                with mock.patch('sys.stdout', new_callable=StringIO) as output:
                    main(['kernel', '--build-dir', str(build)],
                         runner=Scripted(build, ROOT, 'kernel', **commands))
                last = output.getvalue().splitlines()[-1]
                self.assertEqual(last.split()[0], 'total')
                self.assertTrue(last.endswith('  ' + expected), last)

    def test_profile_summaries_match_lab_exclusion_declarations(self):
        commands = {name: 0 for name in LAB_SHARD_GUARDS}
        for profile, excluded in LAB_SHARD_EXCLUDE.items():
            with self.subTest(profile=profile):
                code, summary, _, _ = self.run_profile(profile, **commands)
                self.assertEqual(code, 0, summary['failures'])
                self.assertEqual(summary['excludeLabel'], excluded)

    def test_source_guards_are_real_and_pass_on_this_tree(self):
        for name, argv in source_guard_commands(ROOT):
            with self.subTest(name=name):
                result = default_runner(argv, extra_env=guard_environment(),
                                        combine_stderr=True, stream_output=False)
                if result.returncode == 77:
                    # A guard whose private fixture input the tree lacks skips
                    # with the pinned literal naming the missing path -- and
                    # only that: the named file must really be absent.
                    output = (result.stdout + result.stderr).decode('utf-8', 'replace')
                    literal = ci_verify.PRIVATE_FIXTURE_SKIP_LITERAL
                    self.assertIn(literal, output, output[-2000:])
                    named = output.split(literal, 1)[1].strip().splitlines()[0]
                    self.assertGreater(len(named), 0, 'the skip must name a path')
                    self.assertFalse((ROOT / named).exists(),
                                     named + ' exists, so the skip is not earned')
                    continue
                self.assertEqual(result.returncode, 0, result.stdout[-2000:])

    def test_corpus_submodule_is_initialized_before_source_guards(self):
        code, summary, scripted, _ = self.run_profile()
        self.assertEqual(code, 0, summary['failures'])
        names = stage_names(summary)
        self.assertLess(names.index('corpus-submodule-init'),
                        names.index('source-guard-c-abi'))
        self.assertIn('corpus-submodule-pin', names)

    def test_uninitialized_corpus_status_fails_before_configure(self):
        code, summary, scripted, _ = self.run_profile(**{'corpus-submodule-prefix': '-'})
        self.assertEqual(code, 1)
        self.assertIn('corpus-submodule-pin', failure_stages(summary))
        self.assertFalse(any(argv[0] == 'cmake' and '-S' in argv for argv in scripted.calls))

    def test_live_corpus_lfs_failure_stops_before_guards_and_configure(self):
        code, summary, scripted, _ = self.run_profile(
            'live-sanitizers', **{'corpus-live-feed': 1})
        self.assertEqual(code, 1)
        self.assertIn('corpus-live-feed', failure_stages(summary))
        self.assertNotIn('configure', scripted.names())
        self.assertNotIn('source-guard-c-abi', stage_names(summary))

    def test_corpus_pull_follows_registered_rows_in_release_and_debug(self):
        feed = 'data/ohlcv_ETH-USDT-USDT_1m.csv'
        other = 'data/fixture.csv'
        for profile in ('release', 'debug'):
            for declared in (True, False):
                with self.subTest(profile=profile, declared=declared), \
                        tempfile.TemporaryDirectory() as temporary:
                    build = Path(temporary) / 'build'
                    scripted = Scripted(build, ROOT, profile)

                    def runner(argv, **kwargs):
                        if argv[0] == 'ctest' and '--show-only=json-v1' in argv:
                            rows = []
                            for name, inputs in (('one', [feed]), ('two', [feed, other])):
                                labels = ['ordinary']
                                if declared:
                                    labels.extend('corpus-lfs:' + path for path in inputs)
                                rows.append({'name': name, 'properties': [
                                    {'name': 'LABELS', 'value': labels}]})
                            return Completed(0, json.dumps({'tests': rows}).encode())
                        return scripted(argv, **kwargs)

                    code = run_driver(profile, build, runner)
                    summary = load_summary(build)
                    self.assertEqual(code, 0, summary['failures'])
                    pulls = [argv for argv in scripted.calls if argv[0] == 'git' and 'lfs' in argv]
                    self.assertEqual(pulls, [[
                        'git', '-C', str(ROOT / 'corpus'), 'lfs', 'pull',
                        f'--include={other},{feed}', '--exclude=']] if declared else [])

    def test_build_failure_skips_ctest_and_install(self):
        code, summary, scripted, _ = self.run_profile(build=1)
        self.assertEqual(code, 1)
        self.assertIn('build', failure_stages(summary))
        self.assertNotIn('ctest', scripted.names())
        self.assertNotIn('install', scripted.names())
        self.assertNotIn('smoke-version', scripted.names())

    def test_configure_failure_skips_build(self):
        code, summary, scripted, _ = self.run_profile(configure=1)
        self.assertEqual(code, 1)
        self.assertIn('configure', failure_stages(summary))
        self.assertNotIn('build', scripted.names())
        self.assertNotIn('ctest', scripted.names())

    def test_source_guard_failure_skips_configure(self):
        code, summary, scripted, _ = self.run_profile(**{'source-guard-c-abi': 1})
        self.assertEqual(code, 1)
        self.assertIn('source-guard-c-abi', failure_stages(summary))
        self.assertFalse(any(argv[0] == 'cmake' and '-S' in argv for argv in scripted.calls))

    def test_source_guard_77_without_the_literal_is_a_failure(self):
        # The private-fixture skip is the pinned literal; a bare 77 is not one.
        code, summary, scripted, _ = self.run_profile(**{'source-guard-c-abi': 77})
        self.assertEqual(code, 1)
        self.assertIn('source-guard-c-abi', failure_stages(summary))
        self.assertFalse(any(argv[0] == 'cmake' and '-S' in argv for argv in scripted.calls))

    def test_source_guard_77_with_the_pinned_literal_is_a_named_skip(self):
        # GREEN half of the R2-F3 control: with the overlay ABSENT (this
        # module's world) the guard's 77 + literal is the contract and the run
        # goes on.
        code, summary, scripted, _ = self.run_profile(
            **{'source-guard-native-versions': 'skip-77'})
        self.assertEqual(code, 0, summary['failures'])
        stage = next(stage for stage in summary['stages']
                     if stage['name'] == 'source-guard-native-versions')
        self.assertEqual(stage['status'], 'skipped')
        self.assertEqual(stage['exitCode'], 77)
        self.assertFalse(failure_stages(summary))
        self.assertTrue(any(argv[0] == 'cmake' and '-S' in argv for argv in scripted.calls))

    def test_red_overlay_present_a_source_guard_skip_is_refused(self):
        # RED half of the R2-F3 control: with PINEFORGE_PRIVATE_FIXTURES set
        # the guard's private input is in the tree, so the same 77 + literal is
        # a failure -- and configure never runs. Release with the overlay and
        # no excluded label is the private leg, which runs only the guard that
        # reads the overlay.
        with mock.patch.dict(os.environ, {'PINEFORGE_PRIVATE_FIXTURES': '1'}):
            code, summary, scripted, _ = self.run_profile(
                **{'source-guard-native-versions': 'skip-77'})
        self.assertEqual(code, 1)
        self.assertIn('source-guard-native-versions', failure_stages(summary))
        stage = next(stage for stage in summary['stages']
                     if stage['name'] == 'source-guard-native-versions')
        self.assertEqual(stage['status'], 'failed')
        self.assertFalse(any(argv[0] == 'cmake' and '-S' in argv for argv in scripted.calls))

    def test_green_overlay_absent_an_abi_preparer_skip_is_a_skip(self):
        # GREEN half of the preparer control: absent the overlay, the
        # receipt-gated provider cannot be prepared and its 77 + literal is a
        # skip the run goes on past.
        code, summary, _, _ = self.run_profile(**{'v14-prepare': 'skip-77'})
        self.assertEqual(code, 0, summary['failures'])
        stage = next(stage for stage in summary['stages'] if stage['name'] == 'abi-v14')
        self.assertEqual(stage['status'], 'skipped')

    def test_red_overlay_present_an_abi_preparer_skip_is_refused(self):
        # RED half: with the overlay present the providers' manifests are in
        # the tree, so a preparer that reports one absent did not receive the
        # overlay -- a failure (R2-F3). Release with the overlay and no
        # excluded label is the private leg: it runs the ABI providers and
        # CTest over the registered pinned rows, so its registry holds them.
        pinned = tuple(sorted(ci_verify.private_fixture_rows(ROOT))[
            :FULL_FLOOR['release'] - ABSENT_FLOOR['release']])
        with mock.patch.dict(os.environ, {'PINEFORGE_PRIVATE_FIXTURES': '1'}):
            # The real fixture-absent guard is scripted out so the run reaches
            # the ABI providers; its own refusal is the control above.
            code, summary, _, _ = self.run_profile(
                ctest_shard_inventory=pinned,
                **{'v14-prepare': 'skip-77', 'source-guard-native-versions': 0})
        self.assertEqual(code, 1)
        self.assertIn('abi-v14', failure_stages(summary))

    def test_adapter_spec_shadowing_guard_failure_skips_configure(self):
        # R5 N11 registered this check as a CTest row only, so a shadowed spec
        # field surfaced after a full build; as a source guard (lane P7) it
        # fails every profile -- the kernel one included -- and ci_preflight
        # before configure.
        self.assertIn('source-guard-adapter-spec-shadowing',
                      [name for name, _ in source_guard_commands(ROOT)])
        code, summary, scripted, _ = self.run_profile(
            'kernel', **{'source-guard-adapter-spec-shadowing': 1})
        self.assertEqual(code, 1)
        self.assertIn('source-guard-adapter-spec-shadowing', failure_stages(summary))
        self.assertFalse(any(argv[0] == 'cmake' and '-S' in argv for argv in scripted.calls))

    def test_native_include_independence_runs_for_release_native_and_kernel_only(self):
        for profile, expected in (("release", True), ("native", True), ("kernel", True),
                                  ("debug", False), ("sanitizers", False)):
            with self.subTest(profile=profile):
                code, summary, _, _ = self.run_profile(profile)
                self.assertEqual(code, 0, summary['failures'])
                self.assertEqual('native-include-independence' in stage_names(summary), expected)

    def test_slow_native_include_compile_passes_real_verifier_stage(self):
        """Slowness must never fail a required check; takes about two minutes on purpose."""
        from shlex import quote

        compiler = shutil.which('c++') or shutil.which('clang++') or shutil.which('g++')
        if not compiler:
            self.skipTest('C++ compiler not found')
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / 'slow.cpp'
            output = root / 'slow.o'
            depfile = root / 'slow.d'
            source.write_text('int slow_native_include_probe() { return 0; }\n')
            wrapper = root / 'slow-c++'
            wrapper.write_text(
                '#!/bin/sh\nset -e\nsleep 122\n'
                f'exec {quote(compiler)} "$@"\n')
            wrapper.chmod(0o755)
            fixture = root / 'compile_fixture.py'
            fixture.write_text(
                'from pathlib import Path\n'
                'import sys\n'
                'sys.path.insert(0, sys.argv[1])\n'
                'from check_native_include_independence import compile_object\n'
                'root = Path(sys.argv[2])\n'
                'result = compile_object(\n'
                '    compiler=str(root / "slow-c++"), flags=["-std=c++17"],\n'
                '    source=root / "slow.cpp", output=root / "slow.o",\n'
                '    depfile=root / "slow.d", include_root=root,\n'
                '    label="slow native include compile")\n'
                'sys.stdout.write(result.stdout)\n'
                'sys.stderr.write(result.stderr)\n'
                'print(f"compile_object exit code: {result.returncode}", flush=True)\n'
                'raise SystemExit(result.returncode)\n')
            cfg = ci_verify.build_config(
                ['release', '--build-dir', str(root / 'build')],
                runner=default_runner, stream_output=False)
            driver = ci_verify.Driver(cfg)
            result = driver.invoke(
                'native-include-independence',
                [sys.executable, str(fixture), str(ROOT / 'scripts'), str(root)])
            diagnostic = (result.stdout + result.stderr).decode('utf-8', 'replace')
            summary = load_summary(cfg.build_dir)
            stage = summary['stages'][0]
            stage_log = (cfg.build_dir / stage['log']).read_text()
            self.assertEqual(result.returncode, 0, diagnostic)
            self.assertIn('compile_object exit code: 0', diagnostic, diagnostic)
            self.assertTrue(output.is_file(), diagnostic)
            self.assertTrue(depfile.is_file(), diagnostic)
            self.assertEqual(stage['exitCode'], 0, diagnostic)
            self.assertEqual(stage['status'], 'passed', diagnostic)
            self.assertEqual(driver.failures, [], diagnostic)
            self.assertEqual(summary['failures'], [], diagnostic)
            for captured in (diagnostic, stage_log):
                for forbidden in ('TIMEOUT', 'TimeoutExpired', 'timed out'):
                    self.assertNotIn(forbidden, captured, diagnostic)
                self.assertNotRegex(captured, r'(?i)\bdeadline\b|\btime\s*limit\b',
                                    diagnostic)

    def test_kernel_asserts_the_kernel_archive_and_others_do_not(self):
        for profile, expected in (("kernel", True), ("release", False), ("native", False)):
            with self.subTest(profile=profile):
                cfg = validate_config(parse_args([profile, '--build-dir', 'tmp-build']))
                argv = native_include_independence_command(cfg, Path('/tmp/prefix'))
                self.assertEqual('--kernel-archive' in argv, expected)
                if expected:
                    archive = argv[argv.index('--kernel-archive') + 1]
                    self.assertEqual(Path(archive).name, 'libpineforge_kernel.a')

    def test_kernel_residuals_gate_runs_for_the_kernel_profile_only(self):
        for profile, expected in (("kernel", True), ("release", False), ("native", False),
                                  ("debug", False), ("sanitizers", False)):
            with self.subTest(profile=profile):
                code, summary, _, _ = self.run_profile(profile)
                self.assertEqual(code, 0, summary['failures'])
                self.assertEqual('kernel-residuals' in stage_names(summary), expected)

    def test_kernel_residuals_command_names_the_kernel_archive_and_the_adr(self):
        cfg = validate_config(parse_args(['kernel', '--build-dir', 'tmp-build']))
        argv = ci_verify.kernel_residuals_command(cfg)
        self.assertEqual(Path(argv[1]).name, 'check_kernel_residuals.py')
        self.assertEqual(Path(argv[argv.index('--archive') + 1]).name, 'libpineforge_kernel.a')
        self.assertEqual(Path(argv[argv.index('--adr') + 1]).name,
                         '0001-kernel-adapter-boundary.md')
        # R5 lane H-DOCGATES: the ruled-count floors travel with the argv.
        self.assertEqual(argv[argv.index('--min-ruled-identifiers') + 1],
                         str(ci_verify.ADR_RULED_IDENTIFIERS_MIN))
        self.assertEqual(argv[argv.index('--min-ruled-texts') + 1],
                         str(ci_verify.ADR_RULED_TEXTS_MIN))

    def test_kernel_residuals_failure_stops_before_ctest(self):
        code, summary, scripted, _ = self.run_profile('kernel', **{'kernel-residuals': 1})
        self.assertEqual(code, 1)
        self.assertIn('kernel-residuals', failure_stages(summary))
        names = stage_names(summary)
        self.assertLess(names.index('native-include-independence'), names.index('kernel-residuals'))
        self.assertNotIn('ctest', scripted.names())

    def test_kernel_skips_the_receipt_backed_abi_providers(self):
        code, summary, scripted, _ = self.run_profile('kernel')
        self.assertEqual(code, 0, summary['failures'])
        self.assertIn('abi-providers-skipped', stage_names(summary))
        self.assertNotIn('abi-base', scripted.names())
        self.assertNotIn('abi-v16-frozen', scripted.names())
        self.assertNotIn('abi-v18-frozen', scripted.names())
        self.assertIn('ctest', scripted.names())

    def test_native_include_independence_failure_stops_before_abi(self):
        code, summary, scripted, _ = self.run_profile(**{'native-include-independence': 1})
        self.assertEqual(code, 1)
        self.assertIn('native-include-independence', failure_stages(summary))
        self.assertNotIn('abi-base', scripted.names())
        self.assertNotIn('ctest', scripted.names())

    def test_ctest_and_smoke_failures_are_both_collected(self):
        code, summary, scripted, _ = self.run_profile(ctest=8, **{'smoke-stdout': '9.9.9'})
        self.assertEqual(code, 1)
        self.assertIn('ctest', scripted.names())
        self.assertIn('install', scripted.names())
        self.assertIn('smoke-version', scripted.names())
        self.assertIn('ctest', failure_stages(summary))
        self.assertIn('smoke-version-check', failure_stages(summary))
        message = next(item['error'] for item in summary['failures'] if item['stage'] == 'smoke-version-check')
        self.assertIn(repr(expected_version(ROOT)), message)
        self.assertIn(repr('9.9.9'), message)
        self.assertEqual(summary['expectedVersion'], expected_version(ROOT))
        self.assertEqual(summary['actualVersion'], '9.9.9')

    def test_ctest_failure_does_not_hide_install_failure(self):
        code, summary, scripted, _ = self.run_profile(ctest=8, install=1)
        self.assertEqual(code, 1)
        self.assertIn('ctest', failure_stages(summary))
        self.assertIn('install', failure_stages(summary))
        self.assertNotIn('smoke-version', scripted.names())

    def test_successful_scripted_release_exit_zero(self):
        code, summary, scripted, build_dir = self.run_profile()
        self.assertEqual(code, 0, summary['failures'])
        self.assertEqual(summary['status'], 'passed')
        self.assertEqual(summary['exitCode'], 0)
        self.assertEqual(summary['versionSource'], 'FILE')
        self.assertIn('abi-base', stage_names(summary))
        self.assertIn('abi-prior', stage_names(summary))
        self.assertIn('abi-v13', stage_names(summary))
        self.assertIn('abi-v14', stage_names(summary))
        self.assertIn('abi-v15-frozen', stage_names(summary))
        self.assertIn('abi-v16-frozen', stage_names(summary))
        self.assertIn('abi-v18-frozen', stage_names(summary))
        names = stage_names(summary)
        self.assertLess(names.index('build'), names.index('abi-base'))
        self.assertLess(names.index('abi-base'), names.index('abi-prior'))
        self.assertLess(names.index('abi-prior'), names.index('ctest'))
        self.assertLess(names.index('abi-prior'), names.index('abi-v13'))
        self.assertLess(names.index('abi-v13'), names.index('abi-v14'))
        self.assertLess(names.index('abi-v14'), names.index('abi-v15-frozen'))
        self.assertLess(names.index('abi-v15-frozen'), names.index('abi-v16-frozen'))
        self.assertLess(names.index('abi-v16-frozen'), names.index('abi-v18-frozen'))
        self.assertLess(names.index('abi-v18-frozen'), names.index('ctest'))
        self.assertIn('ctest', scripted.names())
        self.assertIn('install', scripted.names())
        self.assertTrue((build_dir / 'ci-logs' / 'ctest.log').is_file())
        self.assertTrue((build_dir / 'ci-summary.json').is_file())
        ctest_argv = next(argv for argv in scripted.calls if argv[0] == 'ctest' and '--test-dir' in argv)
        if ctest_supports_junit(scripted):
            self.assertIn('--output-junit', ctest_argv)
            self.assertEqual(Path(ctest_argv[ctest_argv.index('--output-junit') + 1]).resolve(),
                             (build_dir / 'ctest-junit.xml').resolve())

    def test_ctest_label_exclusion_is_forwarded_to_ctest_argv(self):
        code, summary, scripted, _ = self.run_profile(
            extra=['--exclude-label', 'l4-pending'])
        self.assertEqual(code, 0, summary['failures'])
        ctest_argv = next(
            argv for argv in scripted.calls if argv[0] == 'ctest' and '--test-dir' in argv)
        self.assertIn('-LE', ctest_argv)
        self.assertEqual(ctest_argv[ctest_argv.index('-LE') + 1], 'l4-pending')

    def test_pr_exclusion_proves_registered_minus_labelled_equals_ran(self):
        self.assertEqual(ci_verify.EXCLUDED_REGISTERED_MIN,
                         {'debug': 851, 'sanitizers': 842, 'native': 947,
                          'release': 870, 'kernel': 322})
        self.assertNotIn('test_open_report_rows_flat', ci_verify.PINNED_SLOW_TEST_ROWS)
        self.assertNotIn('test_open_report_rows_flat_slices_cover',
                         ci_verify.PINNED_SLOW_TEST_ROWS)
        self.assertEqual({
            'test_open_report_rows_flat_slice_1',
            'test_open_report_rows_flat_slice_2',
            'test_open_report_rows_flat_slice_3',
            'test_open_report_rows_flat_slice_4',
            'test_open_report_rows_flat_slice_5',
            'test_open_report_rows_flat_slice_6',
            'test_open_report_rows_flat_slice_7',
            'test_open_report_rows_flat_slice_8',
        }, {name for name in ci_verify.PINNED_SLOW_TEST_ROWS
            if name.startswith('test_open_report_rows_flat')})
        for profile, registered in ci_verify.EXCLUDED_REGISTERED_MIN.items():
            with self.subTest(profile=profile):
                code, summary, scripted, _ = self.run_profile(
                    profile, extra=['--exclude-label', 'slow'])
                self.assertEqual(code, 0, summary['failures'])
                self.assertEqual(summary['ctestRegistered'], registered)
                self.assertEqual(summary['ctestSelected'], registered - 5)
                self.assertEqual(summary['ctestRows'], registered - 5)
                self.assertIn('ctest-exclusion', stage_names(summary))
                self.assertNotIn('ctest-floor', stage_names(summary))
                self.assertIn('ctest-list-all', stage_names(summary))
                self.assertIn('ctest-list-selected', stage_names(summary))

    def test_no_profile_bounds_a_stage_by_default(self):
        # Owner rule, 2026-10-12: no time limit of ours may fail a run for
        # slowness. The scripted runner rejects deadline keywords, and CTest
        # receives an explicit zero default per-test timeout.
        for profile, extra in (('sanitizers', []),
                               ('sanitizers', ['--exclude-label', 'slow']),
                               ('debug', []), ('debug', ['--exclude-label', 'slow']),
                               ('release', []), ('kernel', []),
                               ('native', []), ('live-sanitizers', []), ('live-tsan', [])):
            with self.subTest(profile=profile, extra=extra):
                code, summary, scripted, _ = self.run_profile(profile, extra=extra)
                self.assertEqual(code, 0, summary['failures'])
                self.assertTrue(scripted.invocations)
                self.assertNotIn('testTimeoutSeconds', summary)
                self.assertNotIn('ctestTimeoutSeconds', summary)
                ctest_argv = next(argv for argv in scripted.invocations
                                  if argv[0] == 'ctest' and '--output-on-failure' in argv)
                self.assertEqual(ctest_argv[ctest_argv.index('--timeout') + 1], '0')

    def test_ctest_discovery_count_rejects_missing_or_ambiguous_summary(self):
        self.assertEqual(ci_verify.ctest_list_count(b'Test #1: a\nTotal Tests: 1\n'), 1)
        self.assertIsNone(ci_verify.ctest_list_count(b'No tests were found\n'))
        self.assertIsNone(ci_verify.ctest_list_count(b'Total Tests: 1\nTotal Tests: 2\n'))

    def test_pr_exclusion_refuses_lost_registration_or_label(self):
        for exits in ({'ctest_registered': 652}, {'ctest_labelled': 0},
                      {'ctest_rows': 647}, {'ctest_skipped': ['silent_skip']},
                      {'ctest-list-selected': 'unreadable'},
                      {'ctest-list-excluded': 'unreadable'},
                      {'ctest-list-excluded': 'names-less'},
                      {'ctest-list-excluded': 1}):
            with self.subTest(exits=exits):
                code, summary, _, _ = self.run_profile(
                    'debug', **exits)
                self.assertEqual(code, 1)
                self.assertIn('ctest-exclusion', failure_stages(summary))

    def test_junit_flag_omitted_when_unsupported(self):
        code, summary, scripted, build_dir = self.run_profile(junit_help='absent')
        self.assertEqual(code, 0, summary['failures'])
        ctest_argv = next(argv for argv in scripted.calls if argv[0] == 'ctest' and '--test-dir' in argv)
        self.assertNotIn('--output-junit', ctest_argv)

    def test_ctest_label_exclusion_is_forwarded_to_ctest_execution_run(self):
        code, summary, scripted, _ = self.run_profile(extra=['--exclude-label', 'l4-pending'])
        self.assertEqual(code, 0, summary['failures'])
        ctest_argv = next(
            argv for argv in scripted.calls if argv[0] == 'ctest' and '--test-dir' in argv)
        self.assertIn('-LE', ctest_argv)
        self.assertEqual(ctest_argv[ctest_argv.index('-LE') + 1], 'l4-pending')

    def test_matching_base_is_reused_without_fetch_or_prepare(self):
        code, summary, scripted, _ = self.run_profile(preexisting_base='match')
        self.assertEqual(code, 0, summary['failures'])
        self.assertEqual(summary['abi']['action'], 'reused')
        self.assertNotIn('fetch', scripted.names())
        self.assertNotIn('prepare', scripted.names())

    def test_mismatch_base_refuses_without_deletion_and_still_runs_ctest_install(self):
        code, summary, scripted, build_dir = self.run_profile(preexisting_base='mismatch')
        self.assertEqual(code, 1)
        self.assertEqual(summary['abi']['action'], 'refused')
        self.assertIn('fresh --build-dir', summary['failures'][0]['error'])
        self.assertTrue((build_dir / 'settlement-abi-base' / 'sentinel').is_file())
        self.assertNotIn('prepare', scripted.names())
        self.assertIn('ctest', scripted.names())
        self.assertIn('install', scripted.names())

    def test_fetch_no_tags_only_when_object_missing(self):
        code, summary, scripted, _ = self.run_profile(**{'cat-file': 1})
        self.assertEqual(code, 0, summary['failures'])
        fetch = next(argv for argv in scripted.calls if argv[0] == 'git' and 'fetch' in argv)
        self.assertIn('--no-tags', fetch)
        self.assertNotIn('--tags', fetch)
        self.assertIn(BASE_COMMIT, fetch)
        self.assertIn('prepare', scripted.names())

    def test_present_object_does_not_fetch(self):
        _, _, scripted, _ = self.run_profile()
        self.assertNotIn('fetch', scripted.names())
        self.assertIn('prepare', scripted.names())

    def test_matching_prior_is_reused_without_fetch_or_prepare(self):
        code, summary, scripted, _ = self.run_profile(preexisting_prior='match')
        self.assertEqual(code, 0, summary['failures'])
        self.assertEqual(summary['abiPrior']['action'], 'reused')
        self.assertNotIn('prior-fetch', scripted.names())
        self.assertNotIn('prior-prepare', scripted.names())

    def test_mismatch_prior_refuses_without_deletion_and_keeps_other_checks(self):
        code, summary, scripted, build_dir = self.run_profile(preexisting_prior='mismatch')
        self.assertEqual(code, 1)
        self.assertEqual(summary['abiPrior']['action'], 'refused')
        self.assertIn('abi-prior', failure_stages(summary))
        self.assertIn('fresh --build-dir', summary['failures'][0]['error'])
        self.assertTrue((build_dir / 'settlement-abi-prior' / 'sentinel').is_file())
        self.assertTrue((build_dir / 'settlement-abi-prior' / 'receipt.json').is_file())
        self.assertNotIn('prior-prepare', scripted.names())
        self.assertIn('ctest', scripted.names())
        self.assertIn('install', scripted.names())

    def test_prior_fetch_is_exact_and_only_when_object_missing(self):
        code, summary, scripted, build_dir = self.run_profile(**{'prior-cat-file': 1})
        self.assertEqual(code, 0, summary['failures'])
        fetches = [argv for argv in scripted.calls if argv[0] == 'git' and 'fetch' in argv]
        self.assertEqual(fetches, [['git', '-C', str(ROOT), 'fetch', '--no-tags', '--depth=1',
                                    'origin', PRIOR_COMMIT]])
        self.assertIn('abi-prior-fetch', stage_names(summary))
        prepare = next(argv for argv in scripted.calls
                       if any(Path(part).name == 'prepare_settlement_cpp_abi_base.py' for part in argv)
                       and PRIOR_COMMIT in argv)
        self.assertEqual(prepare[prepare.index('--tree') + 1], PRIOR_TREE)
        self.assertEqual(Path(prepare[prepare.index('--output') + 1]).resolve(),
                         (build_dir / 'settlement-abi-prior').resolve())
        self.assertEqual(prepare[prepare.index('--header-manifest') + 1],
                         str(ROOT / 'tests/fixtures/settlement_cpp_abi/0e18690/manifest.json'))

    def test_v13_provider_uses_its_own_pinned_profile_preparation(self):
        code, summary, scripted, build_dir = self.run_profile(**{'v13-cat-file': 1})
        self.assertEqual(code, 0, summary['failures'])
        self.assertEqual(summary['abiV13']['action'], 'prepared')
        fetches = [argv for argv in scripted.calls if argv[0] == 'git' and 'fetch' in argv]
        self.assertEqual(fetches, [['git', '-C', str(ROOT), 'fetch', '--no-tags', '--depth=1', 'origin', V13_COMMIT]])
        prepare = next(argv for argv in scripted.calls if V13_COMMIT in argv and '--tree' in argv)
        self.assertEqual(prepare[prepare.index('--tree')+1], V13_TREE)
        self.assertEqual(Path(prepare[prepare.index('--output')+1]).resolve(), (build_dir/'native-abi-v13').resolve())
        self.assertEqual(prepare[prepare.index('--header-manifest')+1],
                         str(ROOT/'tests/fixtures/native_cpp_abi/host-c3ed455/manifest.json'))

    def test_v13_provider_failure_is_reported_without_hiding_checks(self):
        code, summary, scripted, _ = self.run_profile(**{'v13-prepare': 1})
        self.assertEqual(code, 1)
        self.assertEqual(summary['abiV13']['action'], 'failed')
        self.assertIn('abi-v13', failure_stages(summary))
        self.assertIn('ctest', scripted.names())
        self.assertIn('install', scripted.names())

    def test_v14_provider_uses_its_own_pinned_profile_preparation(self):
        code, summary, scripted, build_dir = self.run_profile(**{'v14-cat-file': 1})
        self.assertEqual(code, 0, summary['failures'])
        self.assertEqual(summary['abiV14']['action'], 'prepared')
        fetches = [argv for argv in scripted.calls if argv[0] == 'git' and 'fetch' in argv]
        self.assertEqual(fetches, [['git', '-C', str(ROOT), 'fetch', '--no-tags', '--depth=1',
                                    'origin', V14_COMMIT]])
        self.assertIn('abi-v14-fetch', stage_names(summary))
        prepare = next(argv for argv in scripted.calls if V14_COMMIT in argv and '--tree' in argv)
        self.assertEqual(prepare[prepare.index('--tree') + 1], V14_TREE)
        self.assertEqual(Path(prepare[prepare.index('--output') + 1]).resolve(),
                         (build_dir / 'native-abi-v14').resolve())
        self.assertEqual(prepare[prepare.index('--header-manifest') + 1],
                         str(ROOT / 'tests/fixtures/native_cpp_abi/host-f736676/manifest.json'))
        self.assertEqual(Path(prepare[prepare.index('--current-build') + 1]).resolve(),
                         build_dir.resolve())
        self.assertEqual(prepare[prepare.index('--jobs') + 1], '2')

    def test_present_v14_object_does_not_fetch(self):
        code, summary, scripted, _ = self.run_profile(**{'v14-cat-file': 0})
        self.assertEqual(code, 0, summary['failures'])
        self.assertNotIn('v14-fetch', scripted.names())
        self.assertIn('v14-prepare', scripted.names())

    def test_v15_frozen_provider_uses_its_own_pinned_profile_preparation(self):
        code, summary, scripted, build_dir = self.run_profile(**{'v15-frozen-cat-file': 1})
        self.assertEqual(code, 0, summary['failures'])
        self.assertEqual(summary['abiV15Frozen']['action'], 'prepared')
        fetches = [argv for argv in scripted.calls if argv[0] == 'git' and 'fetch' in argv]
        self.assertEqual(fetches, [['git', '-C', str(ROOT), 'fetch', '--no-tags', '--depth=1',
                                    'origin', V15_FROZEN_COMMIT]])
        self.assertIn('abi-v15-frozen-fetch', stage_names(summary))
        prepare = next(argv for argv in scripted.calls if V15_FROZEN_COMMIT in argv and '--tree' in argv)
        self.assertEqual(prepare[prepare.index('--tree') + 1], V15_FROZEN_TREE)
        self.assertEqual(Path(prepare[prepare.index('--output') + 1]).resolve(),
                         (build_dir / 'native-abi-v15-frozen').resolve())
        self.assertEqual(prepare[prepare.index('--header-manifest') + 1],
                         str(ROOT / 'tests/fixtures/native_cpp_abi/host-e7cdf05/manifest.json'))

    def test_v16_frozen_provider_uses_its_own_pinned_profile_preparation(self):
        code, summary, scripted, build_dir = self.run_profile(**{'v16-frozen-cat-file': 1})
        self.assertEqual(code, 0, summary['failures'])
        self.assertEqual(summary['abiV16Frozen']['action'], 'prepared')
        fetches = [argv for argv in scripted.calls if argv[0] == 'git' and 'fetch' in argv]
        self.assertEqual(fetches, [['git', '-C', str(ROOT), 'fetch', '--no-tags', '--depth=1',
                                    'origin', V16_FROZEN_COMMIT]])
        self.assertIn('abi-v16-frozen-fetch', stage_names(summary))
        prepare = next(argv for argv in scripted.calls if V16_FROZEN_COMMIT in argv and '--tree' in argv)
        self.assertEqual(prepare[prepare.index('--tree') + 1], V16_FROZEN_TREE)
        self.assertEqual(Path(prepare[prepare.index('--output') + 1]).resolve(),
                         (build_dir / 'native-abi-v16-frozen').resolve())
        self.assertEqual(prepare[prepare.index('--header-manifest') + 1],
                         str(ROOT / 'tests/fixtures/native_cpp_abi/host-ab9714b/manifest.json'))

    def test_v18_frozen_provider_uses_its_own_pinned_profile_preparation(self):
        code, summary, scripted, build_dir = self.run_profile(**{'v18-frozen-cat-file': 1})
        self.assertEqual(code, 0, summary['failures'])
        self.assertEqual(summary['abiV18Frozen']['action'], 'prepared')
        fetches = [argv for argv in scripted.calls if argv[0] == 'git' and 'fetch' in argv]
        self.assertEqual(fetches, [['git', '-C', str(ROOT), 'fetch', '--no-tags', '--depth=1',
                                    'origin', V18_FROZEN_COMMIT]])
        self.assertIn('abi-v18-frozen-fetch', stage_names(summary))
        prepare = next(argv for argv in scripted.calls if V18_FROZEN_COMMIT in argv and '--tree' in argv)
        self.assertEqual(prepare[prepare.index('--tree') + 1], V18_FROZEN_TREE)
        self.assertEqual(Path(prepare[prepare.index('--output') + 1]).resolve(),
                         (build_dir / 'native-abi-v18-frozen').resolve())
        self.assertEqual(prepare[prepare.index('--header-manifest') + 1],
                         str(ROOT / 'tests/fixtures/native_cpp_abi/host-fc7aad6/manifest.json'))

    def test_matching_v18_frozen_is_reused_without_fetch_or_prepare(self):
        code, summary, scripted, _ = self.run_profile(preexisting_v18_frozen='match')
        self.assertEqual(code, 0, summary['failures'])
        self.assertEqual(summary['abiV18Frozen']['action'], 'reused')
        self.assertNotIn('v18-frozen-fetch', scripted.names())
        self.assertNotIn('v18-frozen-prepare', scripted.names())

    def test_matching_v15_frozen_is_reused_without_fetch_or_prepare(self):
        code, summary, scripted, _ = self.run_profile(preexisting_v15_frozen='match')
        self.assertEqual(code, 0, summary['failures'])
        self.assertEqual(summary['abiV15Frozen']['action'], 'reused')
        self.assertNotIn('v15-frozen-fetch', scripted.names())
        self.assertNotIn('v15-frozen-prepare', scripted.names())

    def test_matching_v16_frozen_is_reused_without_fetch_or_prepare(self):
        code, summary, scripted, _ = self.run_profile(preexisting_v16_frozen='match')
        self.assertEqual(code, 0, summary['failures'])
        self.assertEqual(summary['abiV16Frozen']['action'], 'reused')
        self.assertNotIn('v16-frozen-fetch', scripted.names())
        self.assertNotIn('v16-frozen-prepare', scripted.names())

    def test_matching_v14_is_reused_without_fetch_or_prepare(self):
        code, summary, scripted, _ = self.run_profile(preexisting_v14='match')
        self.assertEqual(code, 0, summary['failures'])
        self.assertEqual(summary['abiV14']['action'], 'reused')
        self.assertNotIn('v14-fetch', scripted.names())
        self.assertNotIn('v14-prepare', scripted.names())

    def test_mismatch_v14_refuses_without_deletion_and_keeps_other_checks(self):
        code, summary, scripted, build_dir = self.run_profile(preexisting_v14='mismatch')
        self.assertEqual(code, 1)
        self.assertEqual(summary['abiV14']['action'], 'refused')
        self.assertIn('abi-v14', failure_stages(summary))
        self.assertIn('fresh --build-dir', summary['failures'][0]['error'])
        self.assertTrue((build_dir / 'native-abi-v14/sentinel').is_file())
        self.assertTrue((build_dir / 'native-abi-v14/receipt.json').is_file())
        self.assertNotIn('v14-prepare', scripted.names())
        self.assertIn('ctest', scripted.names())
        self.assertIn('install', scripted.names())

    def test_v14_directory_without_receipt_is_preserved_and_refused(self):
        code, summary, scripted, build_dir = self.run_profile(preexisting_v14='no-receipt')
        self.assertEqual(code, 1)
        self.assertEqual(summary['abiV14']['action'], 'refused')
        self.assertIn('abi-v14', failure_stages(summary))
        self.assertIn('without a receipt', summary['failures'][0]['error'])
        self.assertTrue((build_dir / 'native-abi-v14/sentinel').is_file())
        self.assertNotIn('v14-prepare', scripted.names())
        self.assertIn('ctest', scripted.names())
        self.assertIn('install', scripted.names())

    def test_v14_provider_failure_is_reported_without_hiding_checks(self):
        code, summary, scripted, _ = self.run_profile(**{'v14-prepare': 1})
        self.assertEqual(code, 1)
        self.assertEqual(summary['abiV14']['action'], 'failed')
        self.assertIn('abi-v14', failure_stages(summary))
        self.assertIn('ctest', scripted.names())
        self.assertIn('install', scripted.names())

    def test_v14_fetch_failure_does_not_prepare_and_keeps_other_checks(self):
        code, summary, scripted, _ = self.run_profile(**{'v14-cat-file': 1, 'v14-fetch': 1})
        self.assertEqual(code, 1)
        self.assertEqual(summary['abiV14']['action'], 'failed')
        self.assertIn('abi-v14-fetch', failure_stages(summary))
        self.assertNotIn('v14-prepare', scripted.names())
        self.assertIn('ctest', scripted.names())
        self.assertIn('install', scripted.names())

    def test_present_prior_object_does_not_fetch(self):
        code, summary, scripted, _ = self.run_profile(**{'prior-cat-file': 0})
        self.assertEqual(code, 0, summary['failures'])
        self.assertNotIn('prior-fetch', scripted.names())
        self.assertIn('prior-prepare', scripted.names())

    def test_prior_fetch_failure_does_not_prepare_and_keeps_other_checks(self):
        code, summary, scripted, _ = self.run_profile(**{'prior-cat-file': 1, 'prior-fetch': 1})
        self.assertEqual(code, 1)
        self.assertEqual(summary['abiPrior']['action'], 'failed')
        self.assertIn('abi-prior-fetch', failure_stages(summary))
        self.assertNotIn('prior-prepare', scripted.names())
        self.assertIn('ctest', scripted.names())
        self.assertIn('install', scripted.names())

    def test_require_websocket_rejects_skip(self):
        code, summary, scripted, _ = self.run_profile(
            'native', extra=['--require-websocket'], **{'require-websocket': 77})
        self.assertEqual(code, 1)
        self.assertIn('require-websocket', scripted.names())
        self.assertIn('require-websocket-skip', failure_stages(summary))
        self.assertTrue(any('cannot accept skip' in (item.get('error') or '')
                            for item in summary['failures']))

    def test_require_websocket_rejects_missing_binary(self):
        code, summary, scripted, _ = self.run_profile(
            'native', extra=['--require-websocket'], omit_ws_binary=True)
        self.assertEqual(code, 1)
        self.assertIn('require-websocket', failure_stages(summary))
        self.assertNotIn('require-websocket', scripted.names())

    def test_native_help_uses_the_built_executable(self):
        code, summary, scripted, build_dir = self.run_profile('native')
        self.assertEqual(code, 0, summary['failures'])
        self.assertIn([str(build_dir.resolve() / 'bin' / 'pineforge-live'), '--help'], scripted.calls)
        names = stage_names(summary)
        self.assertLess(names.index('ctest'), names.index('native-help'))
        self.assertEqual(summary['ctestRegistered'], ci_verify.EXCLUDED_REGISTERED_MIN['native'])
        self.assertEqual(summary['ctestSelected'], summary['ctestRegistered'])
        self.assertEqual(summary['ctestSkipped'], [])

    def test_sanitizer_missing_public_flag_fails_before_build(self):
        code, summary, scripted, _ = self.run_profile('sanitizers', sanitizer_flag='absent')
        self.assertEqual(code, 1)
        self.assertIn('sanitizer-public-flag', failure_stages(summary))
        self.assertNotIn('build', scripted.names())

    def test_sanitizers_profile_passes_public_flag_and_asan_env(self):
        code, summary, scripted, _ = self.run_profile('sanitizers')
        self.assertEqual(code, 0, summary['failures'])
        self.assertIn('sanitizer-public-flag', stage_names(summary))
        ctest = next(stage for stage in summary['stages'] if stage['name'] == 'ctest')
        self.assertEqual(ctest['extraEnvKeys'], ['ASAN_OPTIONS', 'UBSAN_OPTIONS'])
        self.assertNotIn('ctest', failure_stages(summary))

    def test_live_sanitizers_follow_transport_presence_and_run_e2es_under_strict_env(self):
        original_is_file = Path.is_file
        for present in (True, False):
            def is_file(path):
                if path == ROOT / 'runner' / 'transport.cpp':
                    return present
                return original_is_file(path)
            with self.subTest(transport_present=present), mock.patch.object(
                    Path, 'is_file', autospec=True, side_effect=is_file):
                code, summary, scripted, build_dir = self.run_profile('live-sanitizers')
                self.assertEqual(code, 0, summary['failures'])
                self.assertIn('live-sanitizer-coverage', stage_names(summary))
                self.assertIn('live-test-inventory-required', stage_names(summary))
                self.assertIn('abi-providers-skipped', stage_names(summary))
                self.assertEqual(summary['requireWebsocket'], present)
                self.assertEqual(summary['minTests'], LIVE_SANITIZERS_MIN_TESTS - int(not present))
                population = len(scripted._live_registry())
                self.assertEqual(summary['ctestRows'], population)
                self.assertEqual(summary['ctestRegistered'], population)
                self.assertEqual(summary['ctestSelected'], population)
                inventory = next(stage for stage in summary['stages']
                                 if stage['name'] == 'live-test-inventory-required')
                inventory_log = (build_dir / inventory['log']).read_text()
                self.assertEqual('test_native_live_websocket' in inventory_log, present)
                self.assertEqual('require-websocket' in stage_names(summary), present)
                self.assertEqual((build_dir / 'bin' / 'test_native_live_websocket').is_file(), present)
                ctest = next(stage for stage in summary['stages'] if stage['name'] == 'ctest')
                self.assertIn(str((build_dir / 'runner').resolve()), ctest['argv'])
                for name in ('ctest', 'native-help', *(['require-websocket'] if present else [])):
                    stage = next(stage for stage in summary['stages'] if stage['name'] == name)
                    self.assertEqual(stage['extraEnvKeys'], ['ASAN_OPTIONS', 'UBSAN_OPTIONS'])
                self.assertNotIn('abi-base-prepare', scripted.names())
                code, below_floor, _, _ = self.run_profile(
                    'live-sanitizers', ctest_rows=summary['minTests'] - 1)
                self.assertEqual(code, 1)
                self.assertIn('ctest-floor', failure_stages(below_floor))

    def test_live_sanitizers_refuse_an_uninstrumented_or_missing_runner_compile(self):
        for unit in ci_verify.runner_translation_units(ROOT):
            for key in ('runner_flag_missing', 'runner_command_missing'):
                with self.subTest(unit=unit, defect=key):
                    code, summary, scripted, _ = self.run_profile('live-sanitizers', **{key: unit.name})
                    self.assertEqual(code, 1)
                    self.assertIn('live-sanitizer-coverage', failure_stages(summary))
                    self.assertNotIn('build', scripted.names())

    def test_live_tsan_runs_the_same_inventory_and_catches_missing_instrumentation(self):
        code, summary, scripted, _ = self.run_profile('live-tsan')
        self.assertEqual(code, 0, summary['failures'])
        self.assertIn('runner-thread-sanitizer-coverage', stage_names(summary))
        self.assertIn('live-test-inventory-required', stage_names(summary))
        # expectation corrected: 21 -> 31, because the fixture now lists
        # every runner row; the registration floor is not the population.
        self.assertEqual(summary['minTests'], LIVE_SANITIZERS_MIN_TESTS)
        population = len(scripted._live_registry())
        self.assertEqual(summary['ctestRegistered'], population)
        self.assertEqual(summary['ctestSelected'], population)
        self.assertEqual(summary['ctestRows'], population)
        self.assertEqual(summary['ctestSkipped'], [])
        self.assertNotIn('sanitizer-public-flag', stage_names(summary))
        self.assertNotIn('live-sanitizer-coverage', stage_names(summary))
        for name in ('ctest', 'native-help', 'require-websocket'):
            stage = next(stage for stage in summary['stages'] if stage['name'] == name)
            self.assertEqual(stage['extraEnvKeys'], ['TSAN_OPTIONS'])
            self.assertEqual(stage['argv'][:3], ['setarch', os.uname().machine, '-R'])
        for unit in ci_verify.runner_translation_units(ROOT):
            for key in ('runner_flag_missing', 'runner_command_missing'):
                with self.subTest(unit=unit.name, defect=key):
                    code, summary, scripted, _ = self.run_profile('live-tsan', **{key: unit.name})
                    self.assertEqual(code, 1)
                    self.assertIn('runner-thread-sanitizer-coverage', failure_stages(summary))
                    self.assertNotIn('build', scripted.names())

    def test_live_sanitizers_refuse_a_missing_required_row(self):
        names = ci_verify.runner_e2e_test_names(ROOT)
        names.add('test_native_live_equivalence_split')
        if (ROOT / 'runner' / 'transport.cpp').is_file():
            names.add('test_native_live_websocket')
        for x86 in (True, False):
            for name in sorted(names - (set() if x86 else {ci_verify.X86_LINUX_RUNNER_ROW})):
                with self.subTest(row=name, x86=x86), mock.patch.object(
                        ci_verify, 'on_x86_linux', return_value=x86):
                    code, summary, scripted, _ = self.run_profile(
                        'live-sanitizers', live_missing_test=name)
                    self.assertEqual(code, 1)
                    self.assertIn('live-test-inventory-required', failure_stages(summary))
                    self.assertNotIn('ctest', scripted.names())

    def test_live_profiles_ask_for_the_x86_row_where_the_runner_registers_it(self):
        row = ci_verify.X86_LINUX_RUNNER_ROW
        self.assertIn(row, ci_verify.runner_e2e_test_names(ROOT))
        runner = (ROOT / 'runner' / 'CMakeLists.txt').read_text()
        condition = ('CMAKE_SYSTEM_NAME STREQUAL "Linux"\n'
                     '   AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")')
        self.assertEqual(runner.count(f'add_test(NAME {row} '), 1)
        block = runner.split(f'add_test(NAME {row} ', 1)[0].rsplit('\nif(PINEFORGE_BUILD_TESTS', 1)[1]
        self.assertIn(condition, block)
        self.assertNotIn('\nendif()', block)
        for system, machine, asked in (('Linux', 'x86_64', True), ('Linux', 'aarch64', False),
                                       ('Darwin', 'x86_64', False)):
            here = mock.Mock(sysname=system, machine=machine)
            with mock.patch.object(ci_verify.os, 'uname', return_value=here):
                self.assertEqual(ci_verify.on_x86_linux(), asked)
        for profile in ('live-sanitizers', 'live-tsan'):
            with self.subTest(profile=profile), mock.patch.object(
                    ci_verify, 'on_x86_linux', return_value=False):
                code, summary, _, build_dir = self.run_profile(profile, live_missing_test=row)
                self.assertEqual(code, 0, summary['failures'])
                inventory = next(stage for stage in summary['stages']
                                 if stage['name'] == 'live-test-inventory-required')
                self.assertIn(f'{row} is not asked for here, it is registered on x86 Linux alone',
                              (build_dir / inventory['log']).read_text())

    def test_live_sanitizers_refuse_skips_and_unsupported_websockets(self):
        cases = [({'ctest_rows': LIVE_SANITIZERS_MIN_TESTS + 1,
                   'ctest_skipped': ['native_live_e2e']}, 'live-test-skips')]
        if (ROOT / 'runner' / 'transport.cpp').is_file():
            cases.append(({'require-websocket': 77}, 'require-websocket-skip'))
        for defects, stage in cases:
            with self.subTest(defects=defects):
                code, summary, _, _ = self.run_profile('live-sanitizers', **defects)
                self.assertEqual(code, 1)
                self.assertIn(stage, failure_stages(summary))

    def test_smoke_ignores_stderr_noise_and_checks_stdout(self):
        code, summary, _, _ = self.run_profile(**{'smoke-stderr': 'AddressSanitizer noise'})
        self.assertEqual(code, 0, summary['failures'])
        self.assertEqual(summary['actualVersion'], expected_version(ROOT))

    def test_logs_and_summary_omit_environment_secrets(self):
        secret = 's3cret-ci-verify-token-not-for-logs'
        previous = os.environ.get('CI_VERIFY_TEST_SECRET')
        os.environ['CI_VERIFY_TEST_SECRET'] = secret
        os.environ['AWS_SECRET_ACCESS_KEY'] = secret
        try:
            code, summary, scripted, build_dir = self.run_profile()
            self.assertEqual(code, 0, summary['failures'])
            dumped = json.dumps(summary)
            for path in (build_dir / 'ci-logs').glob('*'):
                dumped += path.read_text(errors='replace')
            self.assertNotIn(secret, dumped)
            self.assertFalse(scripted.secret_seen_in_argv)
            self.assertNotIn('AWS_SECRET_ACCESS_KEY', dumped)
        finally:
            os.environ.pop('AWS_SECRET_ACCESS_KEY', None)
            if previous is None:
                os.environ.pop('CI_VERIFY_TEST_SECRET', None)
            else:
                os.environ['CI_VERIFY_TEST_SECRET'] = previous

    def test_ctest_junit_detection_matches_real_ctest(self):
        help_text = default_runner(['ctest', '--help'], extra_env=None,
                                   combine_stderr=True, stream_output=False)
        self.assertEqual(help_text.returncode, 0)
        self.assertEqual(ctest_supports_junit(default_runner),
                         '--output-junit' in help_text.stdout.decode())


class RowFloorDriver(unittest.TestCase):
    """The floor stage in the OVERLAY-PRESENT world:

    the full PRIVATE_FIXTURE_PROFILE_FLOORS population must run, and a skip
    of any row is a lost row. The absent-world controls live in
    PrivateFixtureFloors, which sets the flag itself. The release cases run
    WITHOUT the overlay: with it and no excluded label the release run is the
    private leg, which runs only its pinned rows, and the release floor over
    every public row, install and the smoke consumer belong to the release
    run without the overlay.
    """

    def run_profile(self, profile='release', extra=None, **exits):
        exits.setdefault('source-guard-native-versions', 0)
        overlay = '' if profile == 'release' else '1'
        with mock.patch.dict(os.environ, {'PINEFORGE_PRIVATE_FIXTURES': overlay}):
            return DriverOrderingAndAggregation.run_profile(self, profile, extra=extra, **exits)

    def test_real_ctest_shards_escape_names_and_keep_failed_rows_as_run(self):
        # a/b/c/d have distinct SHA-256 remainders modulo four.
        padding = tuple(f'public_padding_{row}' for row in range(MADE_UP_ROWS))
        names = ('a', 'b', 'c', 'd', 'row.a', 'row[0]', 'row+plus', 'row(one)',
                 'row$money', 'row^start', 'row|pipe', 'row_plain', *padding)
        # Real label discovery must satisfy the unchanged registration floor
        # with public padding, not invented names labelled slow.
        slow_names = SHARD_SLOW_FIXTURE_NAMES
        cmake = shutil.which('cmake')
        self.assertIsNotNone(cmake)

        class RealCTest(Scripted):
            def _configure(self):
                result = super()._configure()
                # CTest's commands below use the real external cmake. The
                # scripted build still needs independent archive and install
                # producers for the Driver's selected-build inventory.
                self.link_outputs = {
                    'pineforge': self.build_dir / 'lib/libpineforge.a',
                    'pineforge_kernel': self.build_dir / 'lib/libpineforge_kernel.a',
                    'pineforge_window_plan': self.build_dir / 'lib/libpineforge_window_plan.so',
                }
                directories = []
                for target, output in self.link_outputs.items():
                    directory = self.build_dir / 'CMakeFiles' / (target + '.dir')
                    directory.mkdir(parents=True, exist_ok=True)
                    directories.append(str(directory))
                    recipe = (f'ar qc "{output}"\nranlib "{output}"\n'
                              if output.suffix == '.a' else f'c++ -shared -o "{output}"\n')
                    (directory / 'link.txt').write_text(recipe)
                (self.build_dir / 'CMakeFiles/TargetDirectories.txt').write_text(
                    '\n'.join(directories) + '\n')
                (self.build_dir / 'cmake_install.cmake').write_text('\n'.join(
                    'file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib" '
                    f'TYPE {kind} FILES "{self.link_outputs[target]}")'
                    for target, kind in (
                        ('pineforge', 'STATIC_LIBRARY'),
                        ('pineforge_kernel', 'STATIC_LIBRARY'),
                        ('pineforge_window_plan', 'SHARED_LIBRARY'))) + '\n')
                inventory = self.build_dir / 'CTestTestfile.cmake'
                failed_row = 'row.a' if self.exits.get('real_failure') else None
                inventory.write_text(''.join(
                    f'add_test("{name}" "{cmake}" "-E" '
                    f'"{"false" if name == failed_row else "true"}")\n'
                    for name in (*self.exits['real_names'], *slow_names))
                    + 'set_tests_properties(' + ' '.join(f'"{name}"' for name in slow_names)
                    + ' PROPERTIES LABELS slow)\n')
                return result

            def __call__(self, argv, **kwargs):
                if argv[0] == 'ctest' and '--test-dir' in argv:
                    return default_runner(argv, **kwargs)
                return super().__call__(argv, **kwargs)

        guard_exits = {name: 0 for name in LAB_SHARD_GUARDS}
        with tempfile.TemporaryDirectory(prefix='ci-real-shards-') as temporary:
            source = Path(temporary)
            summaries = []
            for index in range(1, 5):
                build_dir = source / f'shard-{index}'
                runner = RealCTest(build_dir, ROOT, 'sanitizers', real_names=names, **guard_exits)
                code = run_driver('sanitizers', build_dir, runner,
                                  extra=['--ctest-shard', f'{index}/4'])
                summary = load_summary(build_dir)
                self.assertEqual(code, 0, summary['failures'])
                self.assertEqual(summary['excludeLabel'], 'slow')
                self.assertEqual(summary['ctestExcludedNames'], sorted(slow_names))
                self.assertEqual(summary['ctestRegisteredNames'], sorted((*names, *slow_names)))
                self.assertEqual(summary['ctestUnshardedSelectedNames'], sorted(names))
                summaries.append(summary)
            self.assertIsNone(ci_verify.validate_ctest_shard_union(summaries))
            self.assertEqual(sorted(name for summary in summaries for name in summary['ctestRan']),
                             sorted(names))
            # An actual failed executable is still a row that ran; the
            # CTest process failure must prevent successful verification.
            build_dir = source / 'failure'
            runner = RealCTest(build_dir, ROOT, 'sanitizers', real_names=('row.a', *padding),
                               real_failure=True, **guard_exits)
            code = run_driver('sanitizers', build_dir, runner, extra=['--ctest-shard', '1/1'])
            summary = load_summary(build_dir)
            self.assertNotEqual(code, 0)
            self.assertEqual(summary['status'], 'failed')
            self.assertEqual(summary['ctestRan'], sorted(('row.a', *padding)))
            self.assertIn('ctest', failure_stages(summary))

    def test_full_driver_shards_defer_only_shared_stages_and_prove_local_builds(self):
        guard_exits = {name: 0 for name, _ in source_guard_commands(ROOT)}
        for profile in ('debug', 'kernel'):
            summaries = []
            for index in (1, 2):
                with self.subTest(profile=profile, shard=index):
                    inventory = (*(f'shard_fixture_{row}' for row in range(MADE_UP_ROWS)),
                                 *SHARD_SLOW_FIXTURE_NAMES)
                    code, summary, _, _ = self.run_profile(
                        profile, extra=['--ctest-shard', f'{index}/2'],
                        ctest_shard_inventory=inventory,
                        ctest_shard_labelled=SHARD_SLOW_FIXTURE_NAMES,
                        junit_help='absent', **guard_exits)
                    self.assertEqual(code, 0, summary['failures'])
                    self.assertEqual(summary['ctestRegistered'], len(inventory))
                    for name in ('configure', 'profile-options', 'build', 'stale-binaries',
                                 'native-binary', 'ctest-list-all', 'ctest-list-shard',
                                 'ctest', 'ctest-floor', 'ctest-shard-accounting'):
                        stage = next(stage for stage in summary['stages'] if stage['name'] == name)
                        self.assertEqual(stage['status'], 'passed', name)
                    shared = {name for name, _ in source_guard_commands(ROOT)}
                    if profile == 'kernel':
                        shared |= {'native-include-independence', 'kernel-residuals', 'native-help'}
                    for name in shared:
                        stage = next(stage for stage in summary['stages'] if stage['name'] == name)
                        self.assertEqual(stage['status'], 'passed' if index == 1 else 'deferred',
                                         (name, index))
                    deferred = {stage['name'] for stage in summary['stages']
                                if stage['status'] == 'deferred'}
                    self.assertEqual(deferred, shared if index == 2 else set())
                    self.assertEqual(LAB_RELEASE_PACKAGE.intersection(stage_names(summary)), set())
                    summaries.append(summary)
            self.assertIsNone(ci_verify.validate_ctest_shard_union(summaries))

    def test_kernel_floor_passes_when_ctest_reports_enough_rows(self):
        code, summary, _, _ = self.run_profile('kernel')
        self.assertEqual(code, 0, summary['failures'])
        names = stage_names(summary)
        self.assertIn('ctest-floor', names)
        self.assertLess(names.index('ctest'), names.index('ctest-floor'))
        self.assertLess(names.index('ctest-floor'), names.index('native-help'))
        self.assertEqual(summary['minTests'], FULL_FLOOR['kernel'])
        self.assertEqual(summary['ctestRows'], FULL_FLOOR['kernel'])

    def test_kernel_floor_fails_below_it_without_hiding_native_help(self):
        code, summary, _, _ = self.run_profile('kernel', ctest_rows=FULL_FLOOR['kernel'] - 1)
        self.assertEqual(code, 1)
        self.assertIn('ctest-floor', failure_stages(summary))
        self.assertNotIn('ctest', failure_stages(summary))
        self.assertEqual(LAB_RELEASE_PACKAGE.intersection(stage_names(summary)), set())
        self.assertIn('native-help', stage_names(summary))
        error = next(item['error'] for item in summary['failures'] if item['stage'] == 'ctest-floor')
        self.assertIn(str(FULL_FLOOR['kernel'] - 1), error)
        self.assertIn(str(FULL_FLOOR['kernel']), error)
        self.assertEqual(summary['ctestRows'], FULL_FLOOR['kernel'] - 1)

    def test_kernel_floor_fails_closed_without_a_row_count(self):
        code, summary, _, _ = self.run_profile('kernel', ctest_rows='absent')
        self.assertEqual(code, 1)
        self.assertIn('ctest-floor', failure_stages(summary))
        self.assertIsNone(summary['ctestRows'])

    def test_release_floor_fails_below_it_without_hiding_package_checks(self):
        code, summary, scripted, _ = self.run_profile('release', ctest_rows=ABSENT_FLOOR['release'] - 1)
        self.assertEqual(code, 1)
        self.assertIn('ctest-floor', failure_stages(summary))
        self.assertNotIn('ctest', failure_stages(summary))
        self.assertIn('install', scripted.names())
        self.assertIn('smoke-version', scripted.names())
        error = next(item['error'] for item in summary['failures'] if item['stage'] == 'ctest-floor')
        self.assertIn(str(ABSENT_FLOOR['release'] - 1), error)
        self.assertIn(str(ABSENT_FLOOR['release']), error)
        self.assertIn('release profile', error)
        self.assertEqual(summary['minTests'], ABSENT_FLOOR['release'])

    def test_release_floor_passes_at_it_and_fails_closed_without_a_row_count(self):
        code, summary, _, _ = self.run_profile('release')
        self.assertEqual(code, 0, summary['failures'])
        names = stage_names(summary)
        self.assertLess(names.index('ctest'), names.index('ctest-floor'))
        self.assertEqual(summary['ctestRows'], ABSENT_FLOOR['release'])
        code, summary, _, _ = self.run_profile('release', ctest_rows='absent')
        self.assertEqual(code, 1)
        self.assertIn('ctest-floor', failure_stages(summary))

    def test_floor_counts_rows_that_ran_and_lists_a_skipped_row_beside_them(self):
        # The floor counts the rows that RAN: one row more registered than the
        # floor, and that row skipped, leaves the ran count exactly at the
        # floor. The count itself passes, while the private run refuses the skip.
        code, summary, _, build_dir = self.run_profile(
            'kernel', ctest_rows=FULL_FLOOR['kernel'] + 1,
            ctest_skipped=['test_native_live_websocket'])
        self.assertEqual(code, 1, summary)
        self.assertEqual(failure_stages(summary), ['ctest-private-fixtures'])
        self.assertEqual(summary['ctestRows'], FULL_FLOOR['kernel'])
        self.assertEqual(summary['ctestTotal'], FULL_FLOOR['kernel'] + 1)
        self.assertEqual(summary['ctestSkipped'], ['test_native_live_websocket'])
        self.assertEqual(summary['ctestNotRun'], [])
        self.assertEqual(summary['ctestDisabled'], [])
        log = (build_dir / 'ci-logs' / 'ctest-floor.log').read_text()
        self.assertIn(f'ctest ran {FULL_FLOOR["kernel"]} rows (floor '
                      f'{FULL_FLOOR["kernel"]})', log)
        self.assertIn('not counted: 1 skipped (test_native_live_websocket)', log)

    def test_a_row_that_stops_running_trips_the_floor_though_ctest_still_counts_it(self):
        # CTest's own count includes a skipped row, so before lane Q12 a row
        # that began to skip left the count at the floor and passed.
        for profile in ('kernel', 'release'):
            # run_profile runs release without the overlay, at its absent floor.
            floor = ABSENT_FLOOR[profile] if profile == 'release' else FULL_FLOOR[profile]
            with self.subTest(profile=profile):
                code, summary, scripted, _ = self.run_profile(
                    profile, ctest_rows=floor, ctest_skipped=['test_quietly_skipping'])
                self.assertEqual(code, 1)
                self.assertIn('ctest-floor', failure_stages(summary))
                self.assertNotIn('ctest', failure_stages(summary))
                self.assertEqual('install' in scripted.names(), profile == 'release')
                self.assertEqual(summary['ctestTotal'], floor)
                self.assertEqual(summary['ctestRows'], floor - 1)
                error = next(item['error'] for item in summary['failures']
                             if item['stage'] == 'ctest-floor')
                self.assertIn(f'ctest ran {floor - 1} rows, below the floor of {floor}', error)
                self.assertIn('1 skipped (test_quietly_skipping)', error)

    def test_a_row_ctest_could_not_start_is_not_counted_either(self):
        code, summary, _, _ = self.run_profile(
            'kernel', ctest=8, ctest_rows=FULL_FLOOR['kernel'],
            ctest_not_run=['test_missing_binary'])
        self.assertEqual(code, 1)
        self.assertIn('ctest', failure_stages(summary))
        self.assertIn('ctest-floor', failure_stages(summary))
        self.assertEqual(summary['ctestRows'], FULL_FLOOR['kernel'] - 1)
        self.assertEqual(summary['ctestNotRun'], ['test_missing_binary'])

    def test_the_floor_still_trips_on_a_real_collapse(self):
        # Every kernel row but one skips, with CTest's count still at the
        # floor; and a release suite that simply shrank.
        skipped = [f'test_row_{number}' for number in range(FULL_FLOOR['kernel'] - 1)]
        code, summary, _, _ = self.run_profile(
            'kernel', ctest_rows=FULL_FLOOR['kernel'], ctest_skipped=skipped)
        self.assertEqual(code, 1)
        self.assertIn('ctest-floor', failure_stages(summary))
        self.assertEqual(summary['ctestRows'], 1)
        code, summary, _, _ = self.run_profile('release', ctest_rows=12)
        self.assertEqual(code, 1)
        self.assertIn('ctest-floor', failure_stages(summary))
        self.assertEqual(summary['ctestRows'], 12)

    def test_floor_fails_closed_on_row_lists_it_cannot_read(self):
        code, summary, _, _ = self.run_profile(
            'kernel', ctest=8, ctest_raw=b'98% tests passed, 3 tests failed out of 999\n')
        self.assertEqual(code, 1)
        self.assertIn('ctest-floor', failure_stages(summary))
        self.assertIsNone(summary['ctestRows'])
        self.assertEqual(summary['ctestTotal'], 999)
        error = next(item['error'] for item in summary['failures']
                     if item['stage'] == 'ctest-floor')
        self.assertIn('cannot read', error)

    def overlay_absent(self):
        # Empty is the unset spelling: the flag counts only when non-empty.
        return mock.patch.dict(os.environ, {'PINEFORGE_PRIVATE_FIXTURES': ''})

    def test_min_tests_override_still_rejects_a_private_skip(self):
        # --min-tests stays the numeric floor (fail-closed below 1, see
        # RowFloorConfig), but private mode independently requires every
        # selected row to run: 4 rows, 1 skipped, and a floor of 3.
        code, summary, _, _ = self.run_profile(
            'native', extra=['--min-tests', '3'], ctest_rows=4, ctest_skipped=['test_skip'])
        self.assertEqual(code, 1)
        self.assertEqual(failure_stages(summary), ['ctest-private-fixtures'])
        self.assertEqual(summary['ctestRows'], 3)
        self.assertIn('test_skip', summary['failures'][0]['error'])
        code, summary, _, _ = self.run_profile(
            'native', extra=['--min-tests', '4'], ctest_rows=4, ctest_skipped=['test_skip'])
        self.assertEqual(code, 1)
        self.assertIn('ctest-floor', failure_stages(summary))

    def test_profiles_without_a_floor_record_rows_but_gate_nothing(self):
        # expectation corrected: a 3-row release run passed ungated -> release
        # left this loop, because lane P7 gives it a row floor (the two tests
        # above pin that floor).
        # Debug and sanitizers use exclusion accounting with null floors;
        # their scripted runs must account for the selected population.
        for profile in ('native',):
            with self.subTest(profile=profile):
                code, summary, _, _ = self.run_profile(profile, ctest_rows=3)
                self.assertEqual(code, 0, summary['failures'])
                self.assertNotIn('ctest-floor', stage_names(summary))
                self.assertIsNone(summary['minTests'])
                self.assertEqual(summary['ctestRows'], 3)

    def test_min_tests_gates_any_profile_and_overrides_the_kernel_default(self):
        for profile in ('release', 'native'):
            with self.subTest(profile=profile):
                code, summary, _, _ = self.run_profile(
                    profile, extra=['--min-tests', '4'], ctest_rows=3)
                self.assertEqual(code, 1)
                self.assertIn('ctest-floor', failure_stages(summary))
                self.assertEqual(summary['minTests'], 4)
        for profile in ('kernel', 'release'):
            with self.subTest(profile=profile):
                code, summary, _, _ = self.run_profile(
                    profile, extra=['--min-tests', '2'], ctest_rows=3)
                self.assertEqual(code, 0, summary['failures'])
                self.assertEqual(summary['minTests'], 2)
                self.assertIn('ctest-floor', stage_names(summary))


PRIVATE_FIXTURE_LABEL_CALL = re.compile(
    r'set_tests_properties\(\s*(?P<rows>[^()]*?)\s+PROPERTIES\b[^()]*?\bLABELS\s+'
    + re.escape(ci_verify.PRIVATE_FIXTURE_LABEL) + r'\b')
ROW_VARIABLE = re.compile(r'\$\{([A-Za-z_]\w*)\}')
CMAKE_HEAD = re.compile(r'^\s*([A-Za-z_]\w*)\s*\(')


def _cmake_statements(text: str):
    """Split CMake text into (line number, statement) pairs at balanced parens."""
    statements, buffer, depth, line = [], [], 0, 0
    for number, raw in enumerate(text.splitlines(), 1):
        stripped = raw.strip()
        if not buffer and (not stripped or stripped.startswith('#')):
            continue
        if not buffer:
            line = number
        buffer.append(raw)
        depth += raw.count('(') - raw.count(')')
        if depth <= 0:
            statements.append((line, '\n'.join(buffer)))
            buffer, depth = [], 0
    if buffer:
        statements.append((line, '\n'.join(buffer)))
    return statements


def _statement_arguments(statement: str) -> str:
    return statement[statement.index('(') + 1:statement.rindex(')')]


def _split_values(fragment: str):
    return [token for token in fragment.replace('\n', ' ').split() if token]


def _substitute(token: str, bindings: dict, environment: dict, *, path, line: int,
                depth: int = 0):
    """One token with every ${variable} resolved from the surrounding walk.

    set() values stay raw in the environment and are resolved here on use, so
    a variable that never reaches a row name cannot fail the walk; one that
    does reach a row name raises ValueError naming file:line -- the walk never
    emits a row name it cannot read.
    """
    def resolve(match):
        name = match.group(1)
        if name in bindings:
            return str(bindings[name])
        if name in environment and depth < 8:
            return ';'.join(_substitute(item, bindings, environment, path=path,
                                        line=line, depth=depth + 1)
                            for item in environment[name])
        raise ValueError(
            f'{path}:{line}: cannot expand ${{{name}}} in {token!r}; the '
            'private_fixtures label walk does not skip what it cannot read')
    return ROW_VARIABLE.sub(resolve, token)


class _LabelWalk:
    """Expand CMake row names for the test properties of interest.

    The walk models set(), list(APPEND), foreach (literal / IN ITEMS /
    IN LISTS over a bound list) and if(<bound variable> STREQUAL "<literal>"),
    and reads unit registrations at the call site, where their arguments
    are bound. A foreach or include() whose list it cannot
    resolve, or a row name carrying a variable it cannot resolve, raises with
    file:line -- never a silently smaller population. An if() whose condition
    it does not model is walked on BOTH branches: the pinned file is the union
    over both worlds (fixtures present / absent), so union is the right
    reading there, while a STREQUAL on a bound loop variable must pick one
    branch because the branch bodies bind different clock values.
    """

    marker = ci_verify.PRIVATE_FIXTURE_LABEL

    def __init__(self):
        self.names = set()
        self.path = Path('.')
        self.statements = []

    def walk_file(self, path: Path) -> None:
        self.visited = set()
        self.source_dir = Path(path).resolve().parent
        self.project_dir = _project_root(Path(path).resolve())
        self._walk_into(Path(path), {}, {})

    def _walk_into(self, path: Path, bindings: dict, environment: dict) -> None:
        """Run one CMake file's statements in the current scope (include() is
        CMake semantics: same scope, and a label inside the included file
        counts exactly like one here)."""
        path = Path(path).resolve()
        if path in self.visited:
            return
        self.visited.add(path)
        previous = self.path, self.statements
        self.statements = [(cmd.line, f'{cmd.name.lower()}({cmd.body})', source)
                           for source, cmd in registration_statements(path)]
        self._run(0, len(self.statements), bindings, environment)
        self.path, self.statements = previous

    def _body_carries_labels(self, start: int, end: int) -> bool:
        return any(self.marker in statement or
                   (self.marker == ci_verify.PRIVATE_FIXTURE_LABEL
                    and statement.startswith('pineforge_add_unit_test('))
                   for _, statement, _ in self.statements[start:end])

    def _statement_carries_labels(self, statement: str) -> bool:
        return (statement.lstrip().startswith('set_tests_properties')
                and ci_verify.PRIVATE_FIXTURE_LABEL in statement)

    def _record_properties(self, statement, bindings, environment, line):
        if self._statement_carries_labels(statement):
            match = PRIVATE_FIXTURE_LABEL_CALL.search(statement)
            if not match:
                raise ValueError(
                    f'{self.path}:{line}: a {ci_verify.PRIVATE_FIXTURE_LABEL} '
                    'call in a shape this walk cannot read')
            for token in _split_values(match.group('rows')):
                self.names.add(_substitute(token, bindings, environment,
                                           path=self.path, line=line))

    def _record_unit_test(self, statement, bindings, environment, line):
        scope = dict(bindings, CMAKE_CURRENT_SOURCE_DIR=self.source_dir,
                     PROJECT_SOURCE_DIR=self.project_dir)

        def expand(token):
            return _substitute(token, scope, environment, path=self.path, line=line).strip('"')

        try:
            target, *arguments = ci_verify._cmake_arguments(_statement_arguments(statement))
        except ValueError as error:
            raise ValueError(f'{self.path}:{line}: unreadable unit test call: {error}') from error
        words = [word for token in arguments for word in expand(token).split(';')]
        try:
            options = unit_test_options(words)
        except ValueError as error:
            raise ValueError(f'{self.path}:{line}: {error}') from error
        if 'FIXTURE' not in options or (self.source_dir / options['FIXTURE'][0]).exists():
            return

        absent = {name for token in environment.get('_pf_kernel_absent_rows', ())
                  for name in expand(token).split(';')}
        for name in unit_test_rows(expand(target), options):
            if not LITERAL_NAME_RE.fullmatch(name):
                raise ValueError(f'{self.path}:{line}: unreadable unit row {name!r}')
            if name not in absent:
                self.names.add(name)

    def _block_bounds(self, index: int):
        """(body_end, else_index, block_end) for the block at `index`."""
        depth, else_index = 0, None
        for cursor in range(index, len(self.statements)):
            head = CMAKE_HEAD.match(self.statements[cursor][1])
            head = head.group(1) if head else ''
            if head in ('if', 'foreach', 'function'):
                depth += 1
            elif head in ('endif', 'endforeach', 'endfunction'):
                depth -= 1
                if depth == 0:
                    return cursor, else_index, cursor
            elif head == 'else' and depth == 1:
                else_index = cursor
        raise ValueError(f'{self.path}:{self.statements[index][0]}: unclosed block')

    def _run(self, start: int, end: int, bindings: dict, environment: dict) -> None:
        index = start
        while index < end:
            line, statement, self.path = self.statements[index]
            head = CMAKE_HEAD.match(statement)
            head = head.group(1) if head else ''
            if (head == 'function' and _statement_arguments(statement).lower().split()[:1]
                    == ['pineforge_add_unit_test']):
                _, _, block_end = self._block_bounds(index)
                index = block_end + 1
            elif head == 'pineforge_add_unit_test':
                if self.marker == ci_verify.PRIVATE_FIXTURE_LABEL:
                    self._record_unit_test(statement, bindings, environment, line)
                index += 1
            elif head == 'set':
                values = _split_values(_statement_arguments(statement))
                environment[values[0].strip('"')] = list(values[1:])
                index += 1
            elif head == 'list' and _split_values(_statement_arguments(statement))[:1] == ['APPEND']:
                values = _split_values(_statement_arguments(statement))
                environment.setdefault(values[1].strip('"'), []).extend(values[2:])
                index += 1
            elif head == 'foreach':
                body_end, _, block_end = self._block_bounds(index)
                header = _split_values(_statement_arguments(statement))
                variable, items = None, []
                if len(header) >= 3 and header[1] == 'IN' and header[2] == 'LISTS':
                    variable = header[0]
                    try:
                        for list_name in header[3:]:
                            items.extend(environment[list_name])
                    except KeyError as error:
                        if self._body_carries_labels(index + 1, body_end):
                            raise ValueError(
                                f'{self.path}:{line}: cannot resolve the foreach list '
                                f'{error.args[0]!r} in a block carrying a '
                                f'{self.marker} property') from error
                        index = block_end + 1
                        continue
                elif len(header) >= 2 and header[1] == 'IN' and header[2] == 'ITEMS':
                    variable, items = header[0], header[3:]
                elif header:
                    variable, items = header[0], header[1:]
                else:
                    raise ValueError(f'{self.path}:{line}: unreadable foreach header')
                for item in items:
                    try:
                        bindings[variable] = _substitute(item, bindings, environment,
                                                         path=self.path, line=line)
                    except ValueError:
                        if self._body_carries_labels(index + 1, body_end):
                            raise
                        continue
                    self._run(index + 1, body_end, bindings, environment)
                bindings.pop(variable, None)
                index = block_end + 1
            elif head == 'if':
                body_end, else_index, block_end = self._block_bounds(index)
                condition = _statement_arguments(statement)
                taken = _condition_value(condition, bindings, environment)
                if self._statement_carries_labels(statement):
                    raise ValueError(f'{self.path}:{line}: unreadable condition {statement!r}')
                then_end = else_index if else_index is not None else body_end
                # A kernel-only exclusion must not remove a row from the
                # union with builds that include the source layer.
                kernel_only = condition.split() == ['NOT', 'PINEFORGE_BUILD_SOURCE_LAYER']
                if kernel_only:
                    absent = environment.get('_pf_kernel_absent_rows', []).copy()
                if taken is True or taken is None:
                    self._run(index + 1, then_end, bindings, environment)
                if kernel_only:
                    environment['_pf_kernel_absent_rows'] = absent
                if taken is False or taken is None:
                    if else_index is not None:
                        self._run(else_index + 1, block_end, bindings, environment)
                index = block_end + 1
            elif head in ('set_tests_properties', 'set_property'):
                self._record_properties(statement, bindings, environment, line)
                index += 1
            elif head == 'include':
                arguments = _split_values(_statement_arguments(statement))
                if not arguments:
                    raise ValueError(f'{self.path}:{line}: unreadable include()')
                target = arguments[0].strip('"')
                target = target.replace('${PROJECT_SOURCE_DIR}', str(self.project_dir))
                target = target.replace('${CMAKE_CURRENT_SOURCE_DIR}', str(self.source_dir))
                if ROW_VARIABLE.search(target):
                    raise ValueError(
                        f'{self.path}:{line}: cannot resolve {target!r}; the walk '
                        'refuses rather than skipping the include')
                included = Path(target)
                if not included.is_file():
                    raise ValueError(
                        f'{self.path}:{line}: include({target!r}) names no file; '
                        'the walk refuses rather than skipping it')
                self._walk_into(included, bindings, environment)
                index += 1
            else:
                index += 1


class _SerialLabelWalk(_LabelWalk):
    """Collect RUN_SERIAL and the exact label independently, across property calls."""

    marker = 'RUN_SERIAL'

    def __init__(self):
        super().__init__()
        self.serial = set()
        self.labelled = set()

    def _record_properties(self, statement, bindings, environment, line):
        if 'RUN_SERIAL' not in statement and 'LABELS' not in statement:
            return
        args = ci_verify._cmake_arguments(_statement_arguments(statement))
        append = False
        if statement.startswith('set_property('):
            if args[0] != 'TEST':
                return
            at = args.index('PROPERTY')
            rows = args[1:at]
            if rows[-1] in ('APPEND', 'APPEND_STRING'):
                append = True
                rows.pop()
            properties = {args[at + 1]: ';'.join(args[at + 2:])}
        else:
            at = args.index('PROPERTIES')
            rows = args[:at]
            properties = dict(zip(args[at + 1::2], args[at + 2::2]))

        for key, members in (('RUN_SERIAL', self.serial), ('LABELS', self.labelled)):
            if key not in properties:
                continue
            value = _substitute(properties[key], bindings, environment, path=self.path, line=line)
            matches = (ci_verify.cmake_on(value) if key == 'RUN_SERIAL'
                       else 'serial-slice' in value.split(';'))
            if append and not matches:
                continue
            for token in rows:
                names = _substitute(token, bindings, environment, path=self.path, line=line)
                if matches:
                    members.update(names.split(';'))
                else:
                    members.difference_update(names.split(';'))


def _condition_value(argument: str, bindings: dict, environment: dict):
    """True/False when the condition is decidable on loop bindings, else None.

    The forms the two files use on labelled rows are `VAR STREQUAL "lit"` and
    `VAR MATCHES "re"` (OR-connected) on a bound loop variable; those decide
    exactly which name a per-case branch registers, so they must be evaluated,
    not union-walked. Every other condition (EXISTS/TARGET/flags) depends on
    the world, and there both branches register the SAME row name, so the walk
    takes both (the pinned file is the union over both worlds).
    """
    terms = [term for term in re.split(r'\s+OR\s+', argument.strip()) if term]
    values = []
    for term in terms:
        tokens = _split_values(term)
        value = None
        if len(tokens) == 3 and tokens[1] in ('STREQUAL', 'MATCHES') \
                and tokens[0] in bindings:
            subject, literal = str(bindings[tokens[0]]), tokens[2].strip('"')
            if tokens[1] == 'STREQUAL':
                value = subject == literal
            else:
                value = re.search(literal, subject) is not None
        values.append(value)
    if any(value is True for value in values):
        return True
    return None if any(value is None for value in values) else False


def _project_root(path: Path) -> Path:
    # The two files that register rows sit one directory under the source root.
    return path.parent.parent if path.parent.name in ('tests', 'runner') else path.parent


def labelled_private_fixture_rows(*cmake_paths):
    """The ctest rows a CMake file labels ``private_fixtures``.

    Every ``set_tests_properties(... PROPERTIES ... LABELS private_fixtures)``
    call contributes every row name it lists, expanded through the loops the
    file binds them with. Unit calls supply their own missing-fixture rows
    (see _LabelWalk). A variable, foreach list or
    include() the walk cannot resolve raises ValueError with file:line -- the
    comparison fails loudly instead of comparing against a silently smaller
    labelled set (the T7 hole: the population was a quiet subset).
    """
    walk = _LabelWalk()
    for path in cmake_paths:
        walk.walk_file(path)
    return walk.names


class PrivateFixtureFloors(unittest.TestCase):
    """The overlay-aware floors and the private_fixtures skip rule.

    PINEFORGE_PRIVATE_FIXTURES selects the world. Set (Lab's overlay is present)
    the full floors apply and a skipped private_fixtures row is a failure;
    unset (public CI) the two RUN floors drop by the pinned private row count
    and the placeholder skips are expected. Each rule has a red and a green
    control here.
    """

    def run_profile(self, profile='release', extra=None, **exits):
        return DriverOrderingAndAggregation.run_profile(self, profile, extra=extra, **exits)

    def overlay_present(self):
        return mock.patch.dict(os.environ, {'PINEFORGE_PRIVATE_FIXTURES': '1'})

    def overlay_absent(self):
        # Empty is the unset spelling: the flag counts only when non-empty.
        return mock.patch.dict(os.environ, {'PINEFORGE_PRIVATE_FIXTURES': ''})

    def overlay_tree(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name)
        (root / 'VERSION').write_text('0.0.0\n')
        (root / 'tests/data').mkdir(parents=True)
        (root / 'tests/private_fixture_paths.txt').write_text(
            '// dirs: 1\n// files: 1\n// paths: 2\nD tests/data\nF tests/data/input.csv\n')
        (root / 'tests/private_fixture_rows.txt').write_text('test_required\n')
        return root

    def overlay_result(self, root, name, output, *, skipped=False):
        build = root / 'build'
        driver = ci_verify.Driver(ci_verify.build_config(
            ['native', '--build-dir', str(build)], source=root, stream_output=False))
        log = build / 'Testing/Temporary/LastTest.log'
        log.parent.mkdir(parents=True, exist_ok=True)
        log.write_text(f'1/1 Test: {name}\nCommand: "python" "test.py"\n'
                       f'Output:\n------------------\n{output}\n<end of output>\n')
        result = named_ctest_output([name], skipped=[name] if skipped else [])
        with mock.patch.object(ci_verify, 'PRIVATE_FIXTURE_ROW_COUNT', 1):
            driver.enforce_test_floor(Completed(0, result), registered=1, selected=1,
                                      registered_names=frozenset({name}))
        return driver.failures

    def test_overlay_skip_does_not_blame_delivery_of_a_present_file(self):
        root = self.overlay_tree()
        path = 'tests/data/input.csv'
        (root / path).write_text('present\n')
        pin = 'b4' * 20
        with mock.patch.dict(os.environ, PINEFORGE_PRIVATE_FIXTURES=pin):
            failures = self.overlay_result(root, 'test_required',
                                           ci_verify.PRIVATE_FIXTURE_SKIP_LITERAL + path,
                                           skipped=True)
        self.assertEqual(len(failures), 1)
        message = failures[0]['error']
        for token in (pin, 'test_required', path, 'present on disk'):
            self.assertIn(token, message)
        self.assertNotIn('fixtures not present', message)

    def test_overlay_refuses_inner_skips_in_an_unpinned_passing_row(self):
        root = self.overlay_tree()
        path = 'tests/data/input.csv'
        pin = 'a7' * 20
        reason = ci_verify.PRIVATE_FIXTURE_SKIP_LITERAL + path
        for output in (f"test_input (Suite) ... skipped '{reason}'\nOK (skipped=1)",
                       f'SKIPPED [1] tests/test_input.py:8: {reason}\n1 passed, 1 skipped in 0.02s',
                       'Ran 2 tests in 0.02s\n\nOK (skipped=1)',
                       '=== 1 passed, 1 skipped in 0.02s ==='):
            with self.subTest(output=output):
                with self.overlay_absent():
                    self.assertFalse(self.overlay_result(root, 'test_suite', output))
                with mock.patch.dict(os.environ, PINEFORGE_PRIVATE_FIXTURES=pin):
                    failures = self.overlay_result(root, 'test_suite', output)
                    self.assertEqual(len(failures), 1)
                    for token in (pin, 'test_suite', path if reason in output else 'no fixture path'):
                        self.assertIn(token, failures[0]['error'])
        (root / path).write_text('present\n')
        with mock.patch.dict(os.environ, PINEFORGE_PRIVATE_FIXTURES=pin):
            for output in ('Ran 2 tests in 0.02s\nOK',
                           "test_optional (Suite) ... skipped 'optional platform'\nOK (skipped=1)",
                           'SKIPPED [2] tests/test_input.py:8: optional host\n2 skipped in 0.02s'):
                self.assertFalse(self.overlay_result(root, 'test_suite', output))

    def test_overlay_promised_path_refusal_reaches_the_failure_summary(self):
        root = self.overlay_tree()
        pin = 'c8' * 20

        def checker(argv, **kwargs):
            self.assertEqual(Path(argv[1]).name, 'check_private_fixture_reads.py')
            return default_runner([argv[0], str(ROOT / 'scripts' / Path(argv[1]).name),
                                   *argv[2:]], **kwargs)

        with mock.patch.dict(os.environ, PINEFORGE_PRIVATE_FIXTURES='1',
                             PINEFORGE_PRIVATE_FIXTURES_SHA=pin):
            driver = ci_verify.Driver(ci_verify.build_config(
                ['native', '--build-dir', str(root / 'build')], source=root,
                runner=checker, stream_output=False))
            self.assertEqual(driver.run(), 1)
        summary = load_summary(root / 'build')
        self.assertEqual(failure_stages(summary), ['private-fixture-paths'])
        for token in (pin, 'tests/data/input.csv'):
            self.assertIn(token, summary['failures'][0].get('error', ''))

    def test_overlay_is_checked_against_the_declared_paths_before_configure(self):
        # This runs the real driver and overlay guard against a disposable
        # source. Stop at tool discovery: no Git, configure or build is needed.
        pin = 'a2' * 20
        from test_run_pytest_no_skips import declared_inputs
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            files = root / 'tests' / 'data'
            files.mkdir(parents=True)
            (root / 'VERSION').write_text('0.0.0\n')
            declared = root / 'tests/private_fixture_paths.txt'
            manifest = ('// dirs: 1\n// files: 2\n// paths: 3\nD tests/data\n'
                        'F tests/data/left.csv\nF tests/data/right.csv\n')
            declared.write_text(manifest)
            (files / 'left.csv').write_text('left\n')
            right = files / 'right.csv'
            declared_inputs((ROOT / 'scripts/check_private_fixture_reads.py',
                             ROOT / 'scripts/private_fixture_policy.py',
                             root / 'VERSION', declared, files / 'left.csv', right))

            def gate(marker, revision=''):
                with mock.patch.dict(os.environ, {'PINEFORGE_PRIVATE_FIXTURES': marker}):
                    driver = ci_verify.Driver(ci_verify.build_config(
                        ['native', '--build-dir', str(root / 'build')], source=root, stream_output=False))
                    # Use the shipping checker with the synthetic root; the
                    # driver still owns whether and when it dispatches it.
                    def run(argv, **kwargs):
                        self.assertEqual(Path(argv[1]).name, 'check_private_fixture_reads.py')
                        return default_runner([argv[0], str(ROOT / 'scripts' / Path(argv[1]).name),
                                               *argv[2:]], **kwargs)
                    driver.cfg.runner = run
                    with mock.patch.dict(os.environ, PINEFORGE_PRIVATE_FIXTURES_SHA=revision), \
                            mock.patch.object(driver, 'collect_tool_versions', return_value=False):
                        driver.run()
                return [(s['status'], (driver.cfg.build_dir / s['log']).read_text())
                        for s in driver.stages if s['name'] == 'private-fixture-paths']

            self.assertEqual(gate(''), [])

            def refused(reason):
                stages = gate(pin)
                self.assertEqual([status for status, log in stages], ['failed'], stages)
                for token in (pin, 'NOT COMPARED', reason):
                    self.assertIn(token, stages[0][1])

            refused('tests/data/right.csv')
            self.assertIn('(revision not supplied)', gate('1')[0][1])
            self.assertIn(pin, gate('1', pin)[0][1])
            right.touch()
            refused('empty')
            right.write_text('right\n')
            self.assertEqual([status for status, log in gate(pin)], ['passed'])
            declared.write_text(manifest.replace('F tests/data/right.csv\n', ''))
            refused('files')
            declared.write_text(manifest.replace('tests/data/right.csv', 'tests/data/left.csv'))
            refused('duplicate')
            declared.write_text(manifest.replace('tests/data/right.csv', '../escaped.csv'))
            refused('path')
            declared.write_text(manifest.replace('tests/data/right.csv', 'tests/data/payload.env'))
            refused('invalid fixture path')
            declared.write_text(manifest)
            right.unlink()
            right.symlink_to(files / 'left.csv')
            refused('symlink')
            declared.write_text('')
            refused('inventory')

    def test_pinned_rows_are_exactly_the_labelled_ctest_rows(self):
        # The skip rule reads the rows by their label, and the label's
        # population is the pinned file P1-B commits. Prove the two agree over
        # BOTH files that register rows, so a labelled row cannot be missed and
        # an unlabelled one cannot be refused. The reader expands the literal
        # foreach forms it finds and raises on a row name it cannot resolve, so
        # a label it cannot read fails here instead of shrinking the set
        # silently (the T7 hole: the population must never be a quiet subset).
        labelled = labelled_private_fixture_rows(
            ROOT / 'tests' / 'CMakeLists.txt', ROOT / 'runner' / 'CMakeLists.txt')
        pinned = set(ci_verify.private_fixture_rows(ROOT))
        probes = driver_probes((ROOT / 'tests' / 'native_live_equivalence_e2e.py').read_text())
        self.assertEqual(len(pinned), ci_verify.PRIVATE_FIXTURE_ROW_COUNT - 1 + len(probes))
        self.assertEqual(pinned, labelled)

    def test_private_label_in_a_globbed_registration_is_compared(self):
        with tempfile.TemporaryDirectory() as directory:
            tests = Path(directory) / 'tests'
            fragments = tests / 'lanes.d'
            fragments.mkdir(parents=True)
            main = tests / 'CMakeLists.txt'
            main.write_text(
                'set(row test_example)\n'
                'file(GLOB LANE_CMAKE CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/lanes.d/*.cmake")\n'
                'list(SORT LANE_CMAKE)\nforeach(lane_file IN LISTS LANE_CMAKE)\n'
                '    include("${lane_file}")\nendforeach()\n')
            part = fragments / 'example.cmake'
            part.write_text('add_test(NAME test_example COMMAND example)\n'
                            'set_tests_properties(${row} PROPERTIES LABELS private_fixtures)\n')
            self.assertEqual(labelled_private_fixture_rows(main), {'test_example'},
                             'private_fixtures comparison omitted an included registration')
            part.write_text(part.read_text().replace('LABELS private_fixtures', 'LABELS slow'))
            self.assertEqual(labelled_private_fixture_rows(main), set())

    def test_unit_fixture_labels_default_and_named_rows_when_missing(self):
        with tempfile.TemporaryDirectory() as directory:
            main = Path(directory) / 'CMakeLists.txt'
            main.write_text('set(row test_named)\n'
                            'set(data input.hpp)\n'
                            'include("${CMAKE_CURRENT_SOURCE_DIR}/parts/rows.cmake")\n')
            part = main.parent / 'parts' / 'rows.cmake'
            part.parent.mkdir()
            part.write_text(
                'pineforge_add_unit_test(test_default FIXTURE ${data}\n'
                '    ROWS ${row} first test_second second\n'
                '    ARGS test_path fixtures/input.csv TWINS test_twin third)\n')
            self.assertEqual(labelled_private_fixture_rows(main), {
                'test_default', 'test_named', 'test_second', 'test_path', 'test_twin'})
            (main.parent / 'input.hpp').touch()
            self.assertEqual(labelled_private_fixture_rows(main), set())

    def test_unit_fixture_without_default_labels_only_named_rows(self):
        with tempfile.TemporaryDirectory() as directory:
            main = Path(directory) / 'CMakeLists.txt'
            main.write_text('pineforge_add_unit_test(test_program NO_DEFAULT_ROW\n'
                            '    FIXTURE fixtures/missing.csv ROWS test_named first)\n')
            self.assertEqual(labelled_private_fixture_rows(main), {'test_named'})

    def test_unit_call_without_fixture_does_not_label_rows(self):
        with tempfile.TemporaryDirectory() as directory:
            main = Path(directory) / 'CMakeLists.txt'
            main.write_text(
                'function(pineforge_add_unit_test test_name)\n'
                '    foreach(_row IN LISTS _unit_names)\n'
                '        set_tests_properties(${_row} PROPERTIES LABELS private_fixtures)\n'
                '    endforeach()\n'
                'endfunction()\n'
                'pineforge_add_unit_test(test_program ARGS test_path fixtures/input.csv)\n')
            self.assertEqual(labelled_private_fixture_rows(main), set())

    def test_unit_fixture_excludes_kernel_absent_rows_individually(self):
        with tempfile.TemporaryDirectory() as directory:
            main = Path(directory) / 'CMakeLists.txt'
            main.write_text('set(_pf_kernel_absent_rows test_program test_absent)\n'
                            'if(NOT PINEFORGE_BUILD_SOURCE_LAYER)\n'
                            '    list(APPEND _pf_kernel_absent_rows test_kept)\n'
                            'endif()\n'
                            'pineforge_add_unit_test(test_program FIXTURE missing.hpp\n'
                            '    ROWS test_absent first test_kept second)\n')
            self.assertEqual(labelled_private_fixture_rows(main), {'test_kept'})

    def test_unresolved_unit_fixture_row_reports_its_call_site(self):
        with tempfile.TemporaryDirectory() as directory:
            main = Path(directory) / 'CMakeLists.txt'
            main.write_text('pineforge_add_unit_test(test_program FIXTURE missing.hpp\n'
                            '    ROWS ${unknown_row} first)\n')
            with self.assertRaisesRegex(ValueError, r'CMakeLists\.txt:1:.*unknown_row'):
                labelled_private_fixture_rows(main)

    def test_unresolved_loop_cannot_hide_unit_fixture_calls(self):
        with tempfile.TemporaryDirectory() as directory:
            main = Path(directory) / 'CMakeLists.txt'
            main.write_text('foreach(row IN LISTS unknown_rows)\n'
                            '    pineforge_add_unit_test(${row} FIXTURE missing.hpp)\n'
                            'endforeach()\n')
            with self.assertRaisesRegex(ValueError, r'CMakeLists\.txt:1:.*unknown_rows'):
                labelled_private_fixture_rows(main)

    def test_red_the_comparison_fails_on_a_real_mismatch(self):
        # RED control for the test above: the same reader over tampered copies.
        # A labelled row the pin does not carry, a pinned row whose label is
        # gone, and a row name the reader cannot expand must each surface --
        # an extra name, a missing name, and a loud ValueError -- never a
        # silently equal set.
        tests_text = (ROOT / 'tests' / 'CMakeLists.txt').read_text()
        runner_text = (ROOT / 'runner' / 'CMakeLists.txt').read_text()
        pinned = set(ci_verify.private_fixture_rows(ROOT))
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / 'tests').mkdir()
            (root / 'runner').mkdir()
            (root / 'runner' / 'CMakeLists.txt').write_text(runner_text)
            # The walk follows include(); the labs file the runner includes must
            # sit beside the copies, or the walk correctly refuses.
            shutil.copyfile(ROOT / 'tests' / 'confirmed_capabilities_refusals.cmake',
                            root / 'tests' / 'confirmed_capabilities_refusals.cmake')
            shutil.copytree(ROOT / 'tests' / 'lanes.d', root / 'tests' / 'lanes.d')
            label = 'LABELS ' + ci_verify.PRIVATE_FIXTURE_LABEL

            (root / 'tests' / 'CMakeLists.txt').write_text(
                tests_text + '\nset_tests_properties(test_row_not_in_the_pin PROPERTIES '
                + label + ')\n')
            labelled = labelled_private_fixture_rows(
                root / 'tests' / 'CMakeLists.txt', root / 'runner' / 'CMakeLists.txt')
            self.assertIn('test_row_not_in_the_pin', labelled - pinned)
            self.assertNotEqual(pinned, labelled)

            first_label = tests_text.index(label)
            (root / 'tests' / 'CMakeLists.txt').write_text(
                tests_text.replace(label, 'LABELS private_fixture_typo', 1))
            labelled = labelled_private_fixture_rows(
                root / 'tests' / 'CMakeLists.txt', root / 'runner' / 'CMakeLists.txt')
            self.assertTrue(pinned - labelled)
            self.assertNotEqual(pinned, labelled)

            (root / 'tests' / 'CMakeLists.txt').write_text(
                tests_text + '\nset_tests_properties(test_${never_bound_variable} PROPERTIES '
                + label + ')\n')
            with self.assertRaises(ValueError) as caught:
                labelled_private_fixture_rows(
                    root / 'tests' / 'CMakeLists.txt', root / 'runner' / 'CMakeLists.txt')
            self.assertIn('never_bound_variable', str(caught.exception))
            self.assertIn('CMakeLists.txt:', str(caught.exception))
            self.assertIn('tests', str(caught.exception))
            self.assertGreater(first_label, 0)

    def test_the_table_is_the_floor_and_profiles_outside_it_keep_their_own(self):
        # The floors are constants of the profile, read from ONE table; the
        # overlay flag picks between the table's two readings and nothing else
        # feeds them. A profile outside the table keeps its declared value, and
        # PRIVATE_FIXTURE_ROW_COUNT bounds the pinned half by construction.
        self.assertEqual(ci_verify.PRIVATE_FIXTURE_PROFILE_FLOORS,
                         # Public registrations affect both fixture modes.
                         # expectation corrected: pinned 309/31 -> 307/29, absent 595/295 -> 597/297,
                         # because two rows that read no private fixture run in public.
                         # expectation corrected: pinned 307 -> 306, absent 597 -> 598 in Release,
                         # because the intrabar table runs in public, too.
                         {'release': (904, 306), 'kernel': (326, 29)})
        self.assertEqual(FULL_FLOOR, {'release': 904, 'kernel': 326})
        self.assertEqual(ABSENT_FLOOR, {'release': 598, 'kernel': 297})
        # expectation corrected: 89 -> 92, because three newly registered slow
        # population names are explicitly pinned.
        # expectation corrected: 92 -> 93, because the raised-boundary name
        # adds one slow pin; the small UINT64_MAX positive control adds none.
        # expectation corrected: 89 -> 90, because test_cr559_map_capacity_cli
        # joins the explicit slow-label policy.
        # expectation corrected: 93 -> 94, because the merged policy retains
        # the four population names and main's additional CLI name.
        # expectation corrected: 94 -> 134, because 48 verifier slices replace eight.
        # expectation corrected: 134 -> 164, because Release owns 30 more script rows.
        # expectation corrected: 164 -> 168, because four more report slices run.
        # expectation corrected: 168 -> 169, because the resident map prefix is slow.
        # expectation corrected: 169 -> 168, the retained sequence sweep is gone; 168 -> 171, two long-run memory rows and the map prefix are pinned.
        # expectation corrected: 171 -> 179, because the two memory cases of the batch outputs and the six rows of the tick list are pinned.
        # expectation corrected: 179 -> 176, because the three slow rows on the roster's opening index left together with that index.
        # expectation corrected: 176 -> 175, because the row that compared two forms of the order core went with the second form.
        # expectation corrected: 175 -> 176, because the batch of a thousand orders is a slow row.
        # expectation corrected: 176 -> 175, because the second row that ran the 100,000 scale-outs went.
        # expectation corrected: 175 -> 174, because the cache sweep of the second file of closed rows went with it.
        # expectation corrected: 174 -> 173, because the schema check of the log of admitted orders went with that log.
        # expectation corrected: 173 -> 175, because two runs of the living memory are slow rows.
        # expectation corrected: 175 -> 177, because two batches of many orders are slow rows.
        # expectation corrected: 177 -> 169, because the eight rows of a reader without a caller went with it.
        # expectation corrected: 169 -> 188, because runner/CMakeLists.txt labels
        # 20 more live rows and arena-bound-formulas-and-runtime.cmake dropped the corpus row.
        # expectation corrected: 188 -> 189, because the row that counts what saving a live run costs is slow.
        # expectation corrected: 189 -> 192, because three more rows count a restart's work.
        # expectation corrected: 192 -> 243, because 51 markets of the calendar check are slow rows.
        self.assertEqual(len(ci_verify.PINNED_SLOW_TEST_ROWS), 243)
        self.assertEqual(LIVE_SANITIZERS_MIN_TESTS, 21)
        for name, (full, pinned) in ci_verify.PRIVATE_FIXTURE_PROFILE_FLOORS.items():
            with self.subTest(profile=name):
                self.assertEqual(ci_verify.PROFILE[name].min_tests, full)
                self.assertLessEqual(pinned, ci_verify.PRIVATE_FIXTURE_ROW_COUNT)
        with self.overlay_absent():
            self.assertFalse(ci_verify.private_fixtures_overlay())
            self.assertIsNone(ci_verify.overlay_aware_floor(ci_verify.PROFILE['debug']))
            self.assertIsNone(ci_verify.overlay_aware_floor(ci_verify.PROFILE['native']))
            self.assertEqual(ci_verify.overlay_aware_floor(ci_verify.PROFILE['live-sanitizers']),
                             LIVE_SANITIZERS_MIN_TESTS)
            for name in ('release', 'kernel'):
                self.assertEqual(ci_verify.overlay_aware_floor(ci_verify.PROFILE[name]),
                                 ABSENT_FLOOR[name])
            self.assertEqual(ci_verify.profile_min_tests(ci_verify.PROFILE['kernel'], ROOT),
                             ABSENT_FLOOR['kernel'])
            self.assertEqual(validate_config(parse_args(['release'])).min_tests,
                             ABSENT_FLOOR['release'])
        with self.overlay_present():
            for name in ('release', 'kernel'):
                self.assertEqual(ci_verify.overlay_aware_floor(ci_verify.PROFILE[name]),
                                 FULL_FLOOR[name])
            self.assertEqual(ci_verify.profile_min_tests(ci_verify.PROFILE['release'], ROOT),
                             FULL_FLOOR['release'])
            self.assertEqual(validate_config(parse_args(['kernel'])).min_tests,
                             FULL_FLOOR['kernel'])
        self.assertEqual(ci_verify.EXCLUDED_REGISTERED_MIN,
                         {'debug': 851, 'sanitizers': 842, 'native': 947,
                          'release': 870, 'kernel': 322})

    def test_overlay_flag_moves_the_floor_and_is_the_only_input(self):
        # F9: the flag must MOVE the value. A test that only reads the
        # overlay-present result cannot fail -- the replaced one never passed
        # the observed skips, so it read the full floor whatever the flag said.
        # This one pins both readings against the table in the same test, so
        # dropping the overlay branch (or the table) fails it either way.
        for name in ('release', 'kernel'):
            with self.subTest(profile=name):
                with self.overlay_present():
                    self.assertEqual(ci_verify.overlay_aware_floor(ci_verify.PROFILE[name]),
                                     FULL_FLOOR[name])
                with self.overlay_absent():
                    floor = ci_verify.overlay_aware_floor(ci_verify.PROFILE[name])
                    self.assertNotEqual(floor, FULL_FLOOR[name])
                    self.assertEqual(floor, ABSENT_FLOOR[name])

    def test_green_overlay_present_all_private_rows_run(self):
        # GREEN (flag set): every private_fixtures row runs, so the run passes.
        # Release with the overlay and no excluded label is the private leg:
        # it runs the registered pinned rows only, held to the pinned count,
        # and leaves the public row to the release run without the overlay.
        pinned = tuple(sorted(ci_verify.private_fixture_rows(ROOT))[
            :FULL_FLOOR['release'] - ABSENT_FLOOR['release']])
        with self.overlay_present():
            code, summary, _, _ = self.run_profile(
                'release', ctest_shard_inventory=(*pinned, 'test_public_row'))
        self.assertEqual(code, 0, summary['failures'])
        self.assertIn('ctest-private-fixtures', stage_names(summary))
        self.assertEqual(summary['ctestRows'], FULL_FLOOR['release'] - ABSENT_FLOOR['release'])

    def test_red_overlay_present_the_two_world_row_does_not_stand_in_for_a_pinned_row(self):
        # The narrowed leg selects the registered pinned rows and the two-world
        # registration row, which every build registers. GREEN: every pinned
        # row and the two-world row run; the floor counts the pinned ones (and
        # floor + 1 rows ran, so the two-world row is not one of them).
        # RED: one pinned row left the registry, so the leg still selects the
        # pinned count of rows, the two-world row among them; that row must
        # not stand in for the lost pinned row.
        floor = FULL_FLOOR['release'] - ABSENT_FLOOR['release']
        two_world = ci_verify.TWO_WORLD_REGISTRATION_ROW
        pinned = tuple(self.pinned_probe(floor))
        with self.overlay_present():
            code, summary, _, _ = self.run_profile(
                'release', ctest_shard_inventory=(*pinned, two_world, 'test_public_row'))
        self.assertEqual(code, 0, summary['failures'])
        self.assertEqual(summary['ctestRows'], floor + 1)
        with self.overlay_present():
            code, summary, _, _ = self.run_profile(
                'release', ctest_shard_inventory=(*pinned[1:], two_world, 'test_public_row'))
        self.assertEqual(summary['ctestRows'], floor)
        self.assertEqual(code, 1)
        errors = [failure['error'] for failure in summary['failures']
                  if failure['stage'] == 'ctest-floor']
        self.assertEqual(len(errors), 1, summary['failures'])
        self.assertIn(two_world, errors[0])
        self.assertIn(f'floor of {floor}', errors[0])

    def private_leg_with_own_rows(self, pins, **exits):
        """The private leg over pinned rows, two rows of the overlay's own and a public one."""
        own = ('test_own_row_one', 'test_own_row_two')
        exits.setdefault('ctest_overlay_rows', own)
        with self.overlay_present():
            code, summary, _, _ = self.run_profile(
                'release', ctest_shard_inventory=(*pins, *own, 'test_public_row'), **exits)
        return code, summary, own

    def test_overlay_present_the_rows_that_the_private_files_register_run(self):
        # The private files register rows of their own under tests/lanes.d. The
        # public list can't name them and no run without the overlay has them:
        # the private leg runs them, and says how many there are and how many
        # it ran.
        floor = FULL_FLOOR['release'] - ABSENT_FLOOR['release']
        code, summary, own = self.private_leg_with_own_rows(self.pinned_probe(floor))
        self.assertEqual(code, 0, summary['failures'])
        self.assertEqual(summary['ctestRows'], floor + len(own))
        self.assertLessEqual(set(own), set(summary['ctestUnshardedSelectedNames']))
        self.assertEqual(summary['ctestExcludedNames'], ['test_public_row'])
        self.assertEqual(summary['ctestPrivateRegistered'], floor + len(own))
        self.assertEqual(summary['ctestPrivatePlayed'], floor + len(own))

    def test_red_overlay_present_a_private_row_that_the_leg_leaves_out_fails(self):
        # Whatever left it out: a row that the private files register and that
        # nobody ran is not green. Here the selection forgets one of the two.
        floor = FULL_FLOOR['release'] - ABSENT_FLOOR['release']
        whole = ci_verify.Driver.private_selection

        def forgetful(driver, registry, stage):
            return tuple(name for name in whole(driver, registry, stage) if name != 'test_own_row_two')

        with mock.patch.object(ci_verify.Driver, 'private_selection', forgetful):
            code, summary, own = self.private_leg_with_own_rows(self.pinned_probe(floor))
        self.assertEqual(code, 1)
        self.assertEqual(failure_stages(summary), ['ctest-private-fixtures'])
        error = summary['failures'][0]['error']
        self.assertIn('test_own_row_two: the private files register it, and this run left it out', error)
        self.assertNotIn('test_own_row_one', error)
        self.assertIn(f'the private files register {floor + 2} rows, {floor + 1} of them were played', error)

    def test_red_overlay_present_own_rows_do_not_stand_in_for_a_pinned_row(self):
        # One pinned row left the registry; two rows of the overlay's own don't
        # make up for it at the floor.
        floor = FULL_FLOOR['release'] - ABSENT_FLOOR['release']
        code, summary, own = self.private_leg_with_own_rows(self.pinned_probe(floor)[1:])
        self.assertEqual(summary['ctestRows'], floor - 1 + len(own))
        self.assertEqual(code, 1)
        self.assertEqual(failure_stages(summary), ['ctest-floor'])
        self.assertIn('2 more rows that the private files register are not counted',
                      summary['failures'][0]['error'])

    def test_red_overlay_present_rows_without_an_origin_fail_closed(self):
        # Without origins, or without git's list of files, a private row looks
        # like a public one: nothing is selected and nothing is built.
        floor = FULL_FLOOR['release'] - ABSENT_FLOOR['release']
        for case in ({'ctest_overlay_rows': None}, {'overlay-tracked-files': 128}):
            with self.subTest(case=case):
                code, summary, _ = self.private_leg_with_own_rows(self.pinned_probe(floor), **case)
                self.assertEqual(code, 1)
                self.assertEqual(failure_stages(summary)[-1], 'ctest-build-mapping')
                self.assertIn('cannot be told from the public ones', summary['failures'][-1]['error'])
                self.assertFalse(summary.get('ctestRows'))

    def test_overlay_registered_rows_follow_each_call_to_its_file(self):
        # A row belongs to the overlay when any file on the way to add_test is
        # one that git doesn't track under tests/; files elsewhere don't count.
        graph = {'files': ['/w/tests/CMakeLists.txt', '/w/tests/lanes.d/public.cmake',
                           '/w/tests/lanes.d/private.cmake', '/w/build/generated.cmake'],
                 'nodes': [{'file': 0}, {'file': 1, 'parent': 0}, {'file': 2, 'parent': 0},
                           {'file': 0, 'parent': 1}, {'file': 0, 'parent': 2}, {'file': 3, 'parent': 0}]}
        rows = {'direct': 0, 'public_lane': 3, 'private_lane': 4, 'private_direct': 2, 'generated': 5}
        inventory = json.dumps({'backtraceGraph': graph, 'tests': [
            {'name': name, 'backtrace': node} for name, node in rows.items()]}).encode()
        tracked = frozenset({'tests/CMakeLists.txt', 'tests/lanes.d/public.cmake'})
        self.assertEqual(ci_verify.overlay_registered_rows(inventory, Path('/w'), tracked),
                         {'private_lane', 'private_direct'})
        with self.assertRaises(KeyError):
            ci_verify.overlay_registered_rows(
                json.dumps({'backtraceGraph': graph, 'tests': [{'name': 'row'}]}).encode(),
                Path('/w'), tracked)

    def test_red_overlay_present_a_private_row_that_skips_fails(self):
        # CTest does not print a skipped test's stdout with --output-on-failure.
        # Model its result log; never associate a neighbour's path with it.
        pin = 'b3' * 20
        rows = ('test_alpha', 'test_beta', 'test_gamma')
        paths = ('tests/invented/one.csv', 'tests/invented/two.csv')
        with tempfile.TemporaryDirectory() as work, mock.patch.dict(
                os.environ, {'PINEFORGE_PRIVATE_FIXTURES': pin}):
            build = Path(work)
            driver = ci_verify.Driver(ci_verify.build_config(['release', '--build-dir', work]))
            log = build / 'Testing/Temporary/LastTest.log'
            log.parent.mkdir(parents=True)
            log.write_text(''.join(
                f'{i}/3 Testing: {name}\n{i}/3 Test: {name}\n'
                f'Command: "cmake" "-E" "echo" "not output"\n'
                f'Output:\n----------------------------------------------------------\n'
                + (ci_verify.PRIVATE_FIXTURE_SKIP_LITERAL + paths[i - 1] + '\n' if i <= 2 else '')
                + '<end of output>\n'
                for i, name in enumerate(rows, 1)))
            with mock.patch.object(driver, 'pinned_private_fixture_rows', return_value=set(rows)):
                driver.enforce_test_floor(Completed(0, ctest_output(
                    FULL_FLOOR['release'] + 3, skipped=rows[:2], disabled=rows[2:])))
            self.assertEqual(failure_stages(driver.summary), ['ctest-private-fixtures'])
            error = driver.failures[0]['error']
        self.assertIn(pin, error)
        for name, path in zip(rows, paths):
            self.assertRegex(error, rf'(?m)^.*{name}.*{re.escape(path)}$')
        self.assertRegex(error, r'(?m)^.*test_gamma.*Disabled$')
        self.assertNotIn('did not reach', error)

    def test_red_overlay_present_unreadable_row_lists_fail_closed(self):
        # F10: with the overlay present and the row lists unreadable, the rule
        # must fail closed -- a floorless profile (debug) has no floor stage to
        # catch it, so a silent return here would pass a run whose CTest output
        # proves nothing.
        with self.overlay_present():
            code, summary, _, _ = self.run_profile(
                'debug', ctest=8, ctest_raw=b'98% tests passed, 3 tests failed out of 999\n')
        self.assertEqual(code, 1)
        self.assertIn('ctest-private-fixtures', failure_stages(summary))

        with self.overlay_present(), tempfile.TemporaryDirectory() as work:
            driver = ci_verify.Driver(ci_verify.build_config(['native', '--build-dir', work]))
            driver.enforce_test_floor(Completed(0, b'100% tests passed, 0 tests failed out of 0\n'))
            self.assertEqual(failure_stages(driver.summary), ['ctest-private-fixtures'])
            self.assertIn('reported 0 rows', driver.failures[0]['error'])

    def test_red_overlay_present_a_disabled_pinned_row_fails(self):
        # F10: a Disabled pinned row is not run either, and CTest leaves it out
        # of its own count, so only this rule can refuse it.
        with self.overlay_present():
            code, summary, _, _ = self.run_profile(
                'debug', ctest_rows=5,
                ctest_disabled=['test_us_eq_a15_margin_brackets_l4a'])
        self.assertEqual(code, 1)
        self.assertIn('ctest-private-fixtures', failure_stages(summary))
        self.assertIn('test_us_eq_a15_margin_brackets_l4a', summary['failures'][0]['error'])

    def pinned_probe(self, count: int) -> list:
        """`count` names that really are in tests/private_fixture_rows.txt."""
        return sorted(ci_verify.private_fixture_rows(ROOT))[:count]

    def test_red_overlay_present_a_truncated_pin_fails_closed(self):
        # F10: a pin file that does not carry the count its own header records
        # cannot speak for the pinned population; the rule refuses it instead
        # of clearing every row it lost. The real Driver method runs against a
        # scratch source whose pin is truncated in half.
        with self.overlay_present(), tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary)
            (source / 'tests').mkdir()
            (source / 'VERSION').write_text('0.0.0\n')
            rows = (ROOT / 'tests' / 'private_fixture_rows.txt').read_text().splitlines()
            (source / 'tests' / 'private_fixture_rows.txt').write_text(
                '\n'.join(rows[:len(rows) // 2]) + '\n')
            cfg = ci_verify.build_config(
                ['kernel', '--build-dir', str(source / 'build')], source=source,
                runner=default_runner, stream_output=False)
            driver = ci_verify.Driver(cfg)
            # expectation corrected: 337 -> 334, because three documentation
            # rows left the registry. The pin check is independent of the floor.
            driver.reject_private_fixture_skips(ci_verify.CTestRows(334))
        self.assertEqual([stage['status'] for stage in driver.stages], ['failed'])
        self.assertIn('a truncated pin cannot clear the rows it lost',
                      driver.stages[0]['error'])

    def test_unlisted_skip_cannot_hide_above_the_floor_or_in_a_floorless_profile(self):
        row = 'unlisted_synthetic_case'
        for profile in ('release', 'kernel', 'native'):
            for shard in (None, '1/2'):
                with self.subTest(profile=profile, shard=shard), self.overlay_present(), \
                        tempfile.TemporaryDirectory() as work:
                    args = [profile, '--build-dir', work]
                    if shard:
                        args += ['--ctest-shard', shard]
                    driver = ci_verify.Driver(ci_verify.build_config(args))
                    names = (row, *(f'ran_{n}' for n in range((driver.cfg.min_tests or 1) + 1)))
                    result = Completed(0, named_ctest_output(names, skipped=(row,)))
                    if shard == '1/2':
                        driver.enforce_sharded_test_floor(result, (*names, 'peer'), (*names, 'peer'),
                                                          names)
                    else:
                        driver.enforce_test_floor(result, registered=len(names), selected=len(names))
                    self.assertTrue(driver.failures, f'{profile} accepted {row} with {shard=}')
                    self.assertIn(row, driver.failures[0]['error'])
                    if shard == '1/2':
                        self.assertIn('ctest-floor', failure_stages(driver.summary))

    def test_private_exclusion_cannot_remove_a_pinned_row_by_another_label(self):
        # Counts balance in every case. Use the Driver's real discovery and
        # selection with invented CTest listings, including the 1/1 route.
        row = 'test_invented_hidden_row'
        selected = tuple(f'selected_{i}' for i in range(MADE_UP_ROWS))
        for shard in (None, '1/1', '2/2'):
            with self.subTest(shard=shard), self.overlay_present(), mock.patch.object(
                    ci_verify.Driver, 'pinned_private_fixture_rows', return_value=frozenset({row})), \
                    mock.patch.object(ci_verify, 'PINNED_SLOW_TEST_ROWS', frozenset({row})):
                profile, label = ('debug', 'slow') if shard == '2/2' else ('native', 'weekend')
                extra = ['--exclude-label', label] + (['--ctest-shard', shard] if shard else [])
                code, summary, _, _ = self.run_profile(
                    profile, extra=extra, ctest_shard_inventory=(*selected, row),
                    ctest_shard_labelled=(row,))
                self.assertEqual(code, 1, summary['failures'])
                self.assertEqual(failure_stages(summary), ['ctest-private-fixtures'])
                self.assertIn(row, summary['failures'][0]['error'])
                self.assertIn(label, summary['failures'][0]['error'])

    def test_overlay_exclusion_cannot_remove_the_registration_check(self):
        required = 'test_two_world_registration'
        inventory = (required, 'optional', *(f'row_{i}' for i in range(MADE_UP_ROWS)))
        pin = 'a5' * 20
        with mock.patch.dict(os.environ, PINEFORGE_PRIVATE_FIXTURES=pin):
            for labelled in ('optional', required):
                with self.subTest(labelled=labelled):
                    code, summary, _, _ = self.run_profile(
                        'native', extra=['--exclude-label', 'weekend'],
                        ctest_shard_inventory=inventory, ctest_shard_labelled=(labelled,))
                    if labelled == 'optional':
                        self.assertEqual(code, 0, summary['failures'])
                    else:
                        self.assertEqual(code, 1)
                        self.assertEqual(failure_stages(summary), ['ctest-private-fixtures'])
                        for token in (required, 'weekend', pin):
                            self.assertIn(token, summary['failures'][0]['error'])

    def test_overlay_accounts_for_lab_tapes_by_execution(self):
        tape = 'test_requested_bar_grid_private_tapes'
        rows = (*self.pinned_probe(1), 'test_two_world_registration', 'optional')
        pin = 'c3' * 20
        with mock.patch.dict(os.environ, PINEFORGE_PRIVATE_FIXTURES=pin):
            for option, registered, expected in (
                    ('OFF', False, 'unavailable'), ('ON', False, 'missing'), ('ON', True, 'ran')):
                with self.subTest(option=option, registered=registered):
                    code, summary, _, _ = self.run_profile(
                        'release', extra=['--min-tests', '1'], cache_lab_only_tests=option,
                        ctest_shard_inventory=(*rows, tape) if registered else rows)
                    if expected == 'missing':
                        self.assertEqual(code, 1)
                        for token in (pin, tape, 'PINEFORGE_LAB_ONLY_TESTS'):
                            self.assertIn(token, summary['failures'][0]['error'])
                    else:
                        self.assertEqual(code, 0, summary['failures'])
                        self.assertEqual(tape in summary['ctestBuildResults']['ran'], registered)
                    self.assertEqual(summary.get('ctestLabOnly', {}).get(tape), expected)
            # A different result keeps the total unchanged in a full run.
            code, summary, _, _ = self.run_profile(
                'native', cache_lab_only_tests='ON', ctest_registered=2,
                ctest_registered_names=(tape, 'optional'),
                ctest_raw=named_ctest_output(('other', 'optional')))
            self.assertEqual(code, 1)
            self.assertEqual(summary['ctestLabOnly'][tape], 'not run')
            self.assertIn(tape, summary['failures'][0]['error'])

    def absent_run(self, profile, registered, pinned_skips, extra_skips=()):
        """A real Driver run of the absent world with a scripted registry."""
        with self.overlay_absent():
            return self.run_profile(
                profile, ctest_registered=registered, ctest_rows=registered,
                ctest_skipped=list(pinned_skips) + list(extra_skips))

    def full_registration(self, profile) -> int:
        """The profile's overlay-present registered population (the table's `full`)."""
        return FULL_FLOOR[profile]

    def test_red_one_public_row_lost_from_the_registry_fails_the_absent_floor(self):
        # Control (a) of R2-F1: the absent floor is a constant, so a run whose
        # registry loses one public row fails even though `ctest -N` went down
        # with it -- the old second term read the run's own registration and
        # sank with it (the pre-R2 head's release absent run was 603 against
        # a floor of 602 with two of main's rows already gone).
        for profile in ('kernel', 'release'):
            registered = self.full_registration(profile)
            pinned = self.pinned_probe(
                ci_verify.PRIVATE_FIXTURE_PROFILE_FLOORS[profile][1])
            with self.subTest(profile=profile, state='the full registration, every '
                                                     'pinned row skipping'):
                code, summary, _, _ = self.absent_run(profile, registered, pinned)
                self.assertEqual(code, 0, summary['failures'])
                self.assertEqual(summary['minTests'], ABSENT_FLOOR[profile])
                self.assertEqual(summary['ctestRows'], ABSENT_FLOOR[profile])
            with self.subTest(profile=profile, state='one public row left the registry'):
                code, summary, _, _ = self.absent_run(profile, registered - 1, pinned)
                self.assertEqual(code, 1)
                self.assertIn('ctest-floor', failure_stages(summary))
                self.assertEqual(summary['minTests'], ABSENT_FLOOR[profile])
                self.assertEqual(summary['ctestRows'], ABSENT_FLOOR[profile] - 1)

    def test_red_one_public_row_registered_but_not_run_fails_the_absent_floor(self):
        # Control (b): an unpinned row that stops running is a loss with no
        # margin to absorb it, even though CTest's own count still holds it.
        for profile in ('kernel', 'release'):
            pinned = self.pinned_probe(
                ci_verify.PRIVATE_FIXTURE_PROFILE_FLOORS[profile][1])
            registered = self.full_registration(profile)
            with self.subTest(profile=profile):
                code, summary, _, _ = self.absent_run(
                    profile, registered, pinned, extra_skips=['test_one_public_row_lost'])
                self.assertEqual(code, 1)
                self.assertIn('ctest-floor', failure_stages(summary))
                self.assertEqual(summary['ctestRows'], ABSENT_FLOOR[profile] - 1)
                self.assertEqual(summary['minTests'], ABSENT_FLOOR[profile])
                error = next(item['error'] for item in summary['failures']
                             if item['stage'] == 'ctest-floor')
                self.assertIn('test_one_public_row_lost', error)
                self.assertIn('below the floor', error)

    def test_green_all_pinned_rows_skip_and_everything_else_runs_passes(self):
        # Control (c): the profile's real overlay-present registration, in the
        # absent world, with exactly its pinned rows skipping -- the run the
        # campaign's absent jobs are, and it passes AT the floor.
        for profile in ('kernel', 'release'):
            registered = self.full_registration(profile)
            pinned = self.pinned_probe(
                ci_verify.PRIVATE_FIXTURE_PROFILE_FLOORS[profile][1])
            with self.subTest(profile=profile):
                code, summary, _, build_dir = self.absent_run(profile, registered, pinned)
                self.assertEqual(code, 0, summary['failures'])
                self.assertEqual(summary['minTests'], ABSENT_FLOOR[profile])
                self.assertEqual(summary['ctestRows'], ABSENT_FLOOR[profile])
                log = (build_dir / 'ci-logs' / 'ctest-floor.log').read_text()
                self.assertIn(f'lowered by {len(pinned)} pinned private-fixture '
                              f'placeholder rows (full floor {FULL_FLOOR[profile]})', log)

    def test_the_heads_real_absent_shapes_at_the_fixed_rule(self):
        # All public account rows run with or without the overlay.
        # expectation corrected: 31 -> 29, because two rows that read no private fixture run in public.
        code, summary, _, _ = self.absent_run(
            'kernel', FULL_FLOOR['kernel'], self.pinned_probe(29))
        self.assertEqual(code, 0, summary['failures'])
        self.assertEqual(summary['minTests'], ABSENT_FLOOR['kernel'])
        self.assertEqual(summary['ctestRows'], ABSENT_FLOOR['kernel'])

        # Drop one public row and one pinned placeholder from Release. Fewer
        # skips must not hide the missing public row from the fixed floor.
        full = FULL_FLOOR['release']
        pinned = full - ABSENT_FLOOR['release']
        code, summary, _, _ = self.absent_run('release', full - 2, self.pinned_probe(pinned - 1))
        self.assertEqual(code, 1)
        self.assertIn('ctest-floor', failure_stages(summary))
        self.assertEqual(summary['minTests'], ABSENT_FLOOR['release'])
        self.assertEqual(summary['ctestRows'], ABSENT_FLOOR['release'] - 1)

    def test_min_tests_values_are_never_lowered(self):
        # Use the same absent run throughout. Requesting the full count must
        # fail even though the default and an explicit absent count both pass.
        full = FULL_FLOOR['kernel']
        absent = ABSENT_FLOOR['kernel']
        pinned = self.pinned_probe(full - absent)
        code, summary, _, _ = self.absent_run('kernel', full, pinned)
        self.assertEqual(code, 0, summary['failures'])
        self.assertEqual(summary['minTests'], absent)
        with self.overlay_absent():
            code, summary, _, _ = self.run_profile(
                'kernel', extra=['--min-tests', str(full)], ctest_registered=full,
                ctest_rows=full, ctest_skipped=pinned)
        self.assertEqual(code, 1)
        self.assertIn('ctest-floor', failure_stages(summary))
        self.assertEqual(summary['minTests'], full)
        with self.overlay_absent():
            code, summary, _, _ = self.run_profile(
                'kernel', extra=['--min-tests', str(absent)], ctest_registered=full,
                ctest_rows=full, ctest_skipped=pinned)
        self.assertEqual(code, 0, summary['failures'])
        self.assertEqual(summary['minTests'], absent)

    def test_the_lowered_note_prints_only_for_the_tables_own_lowering(self):
        # N5: an explicit --min-tests that happens to equal full minus pinned
        # was not lowered by the table; the note must not claim it was. The
        # default floor keeps printing it.
        pinned = self.pinned_probe(
            ci_verify.PRIVATE_FIXTURE_PROFILE_FLOORS['kernel'][1])
        with self.overlay_absent():
            code, summary, _, build_dir = self.run_profile(
                'kernel', extra=['--min-tests', str(ABSENT_FLOOR['kernel'])],
                ctest_registered=FULL_FLOOR['kernel'], ctest_rows=FULL_FLOOR['kernel'],
                ctest_skipped=pinned)
        self.assertEqual(code, 0, summary['failures'])
        log = (build_dir / 'ci-logs' / 'ctest-floor.log').read_text()
        self.assertNotIn('lowered by', log)
        with self.overlay_absent():
            code, summary, _, build_dir = self.run_profile(
                'kernel', ctest_registered=FULL_FLOOR['kernel'],
                ctest_rows=FULL_FLOOR['kernel'], ctest_skipped=pinned)
        self.assertEqual(code, 0, summary['failures'])
        log = (build_dir / 'ci-logs' / 'ctest-floor.log').read_text()
        self.assertIn('lowered by', log)

    def test_the_old_controls_shape_registered_at_the_floor_still_behaves(self):
        # Control (e): the shape the replaced controls drove -- a run that
        # registers exactly the floor -- behaves the same way under the
        # constant: at the floor it passes, one row under it fails closed.
        for profile in ('kernel', 'release'):
            with self.subTest(profile=profile, state='at the floor'):
                code, summary, _, _ = self.absent_run(
                    profile, ABSENT_FLOOR[profile], ())
                self.assertEqual(code, 0, summary['failures'])
                self.assertEqual(summary['minTests'], ABSENT_FLOOR[profile])
            with self.subTest(profile=profile, state='one under'):
                code, summary, _, _ = self.absent_run(
                    profile, ABSENT_FLOOR[profile], ('test_quietly_skipping',))
                self.assertEqual(code, 1)
                self.assertIn('ctest-floor', failure_stages(summary))
                self.assertEqual(summary['ctestRows'], ABSENT_FLOOR[profile] - 1)

    def test_red_overlay_present_any_skipped_row_fails_the_run(self):
        # Control (d): with the overlay present the profile's whole population
        # must run, so ANY row that skips is a lost row -- a pinned one on the
        # private execution rule as well as on the floor.
        for skipped, stages in (
                (['test_us_eq_a15_margin_brackets_l4a'],
                 ['ctest-private-fixtures', 'ctest-floor']),
                (['test_native_live_websocket'], ['ctest-private-fixtures', 'ctest-floor'])):
            with self.subTest(skipped=skipped):
                with self.overlay_present():
                    code, summary, _, _ = self.run_profile(
                        'kernel', ctest_rows=FULL_FLOOR['kernel'],
                        ctest_skipped=skipped)
                self.assertEqual(code, 1)
                self.assertEqual(failure_stages(summary), stages)
                self.assertEqual(summary['ctestRows'], FULL_FLOOR['kernel'] - 1)

    def test_green_overlay_absent_the_profiles_own_population_passes(self):
        # GREEN (flag unset): the profile's real overlay-present registration,
        # in the absent world, with exactly its pinned rows skipping, meets the
        # absent floor exactly.
        pinned = self.pinned_probe(ci_verify.PRIVATE_FIXTURE_PROFILE_FLOORS['release'][1])
        with self.overlay_absent():
            code, summary, _, _ = self.run_profile(
                'release', ctest_registered=FULL_FLOOR['release'],
                ctest_rows=FULL_FLOOR['release'], ctest_skipped=pinned)
        self.assertEqual(code, 0, summary['failures'])
        self.assertEqual(summary['ctestRows'], ABSENT_FLOOR['release'])
        self.assertEqual(summary['minTests'], ABSENT_FLOOR['release'])

    def test_red_overlay_absent_one_row_below_the_floor_fails(self):
        # RED (flag unset): one row under the constant floor fails closed, even
        # though the run registered one row fewer -- the floor does not follow
        # the registry down.
        pinned = self.pinned_probe(ci_verify.PRIVATE_FIXTURE_PROFILE_FLOORS['release'][1])
        with self.overlay_absent():
            code, summary, _, _ = self.run_profile(
                'release', ctest_registered=FULL_FLOOR['release'] - 1,
                ctest_rows=FULL_FLOOR['release'] - 1, ctest_skipped=pinned)
        self.assertEqual(code, 1)
        self.assertIn('ctest-floor', failure_stages(summary))
        self.assertEqual(summary['minTests'], ABSENT_FLOOR['release'])
        error = next(item['error'] for item in summary['failures']
                     if item['stage'] == 'ctest-floor')
        self.assertIn(str(ABSENT_FLOOR['release']), error)

    def test_red_absent_a_pinned_row_that_runs_fails_the_floor(self):
        # N4: a pinned row that RAN without its fixtures is counted by the
        # floor like any public row, so it hides the loss of one of them.
        # Every registered pinned row must skip in the absent world.
        pinned = self.pinned_probe(
            ci_verify.PRIVATE_FIXTURE_PROFILE_FLOORS['kernel'][1])
        with self.overlay_absent():
            code, summary, _, _ = self.run_profile(
                'kernel', ctest_registered=FULL_FLOOR['kernel'],
                ctest_rows=FULL_FLOOR['kernel'], ctest_skipped=pinned[:-1],
                ctest_registered_names=pinned)
        self.assertEqual(code, 1)
        self.assertIn('ctest-floor', failure_stages(summary))
        error = next(item['error'] for item in summary['failures']
                     if item['stage'] == 'ctest-floor')
        self.assertIn('pinned rows that ran: 1', error)
        self.assertIn(pinned[-1], error)
        # One above the absent floor: only the pinned-row check sees it.
        self.assertEqual(summary['ctestRows'], ABSENT_FLOOR['kernel'] + 1)

    def test_green_absent_every_registered_pinned_row_skips(self):
        # N4 GREEN: the same registry with every pinned row skipping passes.
        pinned = self.pinned_probe(
            ci_verify.PRIVATE_FIXTURE_PROFILE_FLOORS['kernel'][1])
        with self.overlay_absent():
            code, summary, _, _ = self.run_profile(
                'kernel', ctest_registered=FULL_FLOOR['kernel'],
                ctest_rows=FULL_FLOOR['kernel'], ctest_skipped=pinned,
                ctest_registered_names=pinned)
        self.assertEqual(code, 0, summary['failures'])

    def test_red_absent_a_listing_without_row_names_fails_closed(self):
        # The rule reads the run's own registry: a listing whose count parses
        # but which carries no names cannot answer, and must fail closed.
        pinned = self.pinned_probe(
            ci_verify.PRIVATE_FIXTURE_PROFILE_FLOORS['kernel'][1])
        with self.overlay_absent():
            code, summary, _, _ = self.run_profile(
                'kernel', ctest_registered=FULL_FLOOR['kernel'],
                ctest_rows=FULL_FLOOR['kernel'], ctest_skipped=pinned,
                **{'ctest-list-all': 'names-less'})
        self.assertEqual(code, 1)
        error = next(item['error'] for item in summary['failures']
                     if item['stage'] == 'ctest-floor')
        self.assertIn('carried no row names', error)

    def test_green_absent_the_named_websocket_skip_does_not_trip_the_floor(self):
        # N6: main's kernel floor counted test_native_live_websocket's 77 as a
        # run (its number sat one below the registered count). The table's full
        # floor counts that row as running, so the one named row keeps the
        # allowance: the run is one short until the websocket skip is credited.
        pinned = self.pinned_probe(
            ci_verify.PRIVATE_FIXTURE_PROFILE_FLOORS['kernel'][1])
        with self.overlay_absent():
            code, summary, _, build_dir = self.run_profile(
                'kernel', ctest_registered=FULL_FLOOR['kernel'],
                ctest_rows=FULL_FLOOR['kernel'],
                ctest_skipped=pinned + [ci_verify.WEBSOCKET_SKIP_ROW])
        self.assertEqual(code, 0, summary['failures'])
        self.assertEqual(summary['ctestRows'], ABSENT_FLOOR['kernel'] - 1)
        log = (build_dir / 'ci-logs' / 'ctest-floor.log').read_text()
        self.assertIn('allowed as on main', log)
        self.assertIn(ci_verify.WEBSOCKET_SKIP_ROW, log)

    def test_red_absent_any_other_unpinned_skip_still_fails(self):
        # N6: the allowance is exactly ONE named row; any other unpinned skip
        # is still a loss with no margin to absorb it.
        pinned = self.pinned_probe(
            ci_verify.PRIVATE_FIXTURE_PROFILE_FLOORS['kernel'][1])
        with self.overlay_absent():
            code, summary, _, _ = self.run_profile(
                'kernel', ctest_registered=FULL_FLOOR['kernel'],
                ctest_rows=FULL_FLOOR['kernel'],
                ctest_skipped=pinned + ['test_another_unpinned_row'])
        self.assertEqual(code, 1)
        self.assertIn('ctest-floor', failure_stages(summary))
        error = next(item['error'] for item in summary['failures']
                     if item['stage'] == 'ctest-floor')
        self.assertIn('below the floor', error)

    def test_red_overlay_absent_an_unpinned_skip_is_a_loss(self):
        # RED (flag unset): a row that skips without being pinned is a loss --
        # there is no margin to absorb it, because the floor is a constant.
        pinned = self.pinned_probe(ci_verify.PRIVATE_FIXTURE_PROFILE_FLOORS['release'][1])
        with self.overlay_absent():
            code, summary, _, _ = self.run_profile(
                'release', ctest_registered=FULL_FLOOR['release'],
                ctest_rows=FULL_FLOOR['release'],
                ctest_skipped=pinned + ['test_quietly_skipping'])
        self.assertEqual(code, 1)
        self.assertIn('ctest-floor', failure_stages(summary))
        self.assertEqual(summary['ctestRows'], ABSENT_FLOOR['release'] - 1)
        self.assertEqual(summary['minTests'], ABSENT_FLOOR['release'])


class PrExclusionWithFixturesAbsent(unittest.TestCase):
    """N1: the --exclude-label branch in the public PR jobs (fixtures absent).

    The PR Release, Debug, kernel and sanitizers jobs run `ctest -LE slow` on a tree without
    the private fixtures: the pinned placeholders are still selected and
    SKIP, and the old rule (ran == selected) failed on every one of them --
    D2's probe of the real Driver (debug, 882 registered, 5 slow, 290 pinned
    skipping) exited 1 with 'CTest registered 882, labelled 5, selected 877,
    but ran 587'. Pinned skips are accepted beside the one named non-Linux
    platform skip covered by RowFloorConfig. Ran plus permitted skips must
    equal selected, so any other unpinned skip and a lost public row fail.
    """

    # A made-up Debug run above its registration floor: five slow rows, all others selected.
    REGISTERED = ci_verify.EXCLUDED_REGISTERED_MIN['debug'] + 58
    SELECTED = REGISTERED - 5

    def run_profile(self, profile='debug', extra=None, **exits):
        exits.setdefault('source-guard-native-versions', 0)
        return DriverOrderingAndAggregation.run_profile(
            self, profile, extra=['--exclude-label', 'slow'] + list(extra or []), **exits)

    def pinned_probe(self, count: int) -> list:
        return sorted(ci_verify.private_fixture_rows(ROOT))[:count]

    def test_release_and_kernel_exclusions_hold_registration_selection_and_pinned_skips(self):
        # D1 floors are independent policy literals, not read back from the
        # implementation being tested. Exercise the real enforcement branch
        # without repeating an engine configure/build or scripted source guard.
        for profile, floor in (('release', 870), ('kernel', 322)):
            pinned = self.pinned_probe(1)
            cases = (
                (floor, floor - 5, floor - 5, pinned, 'passed', ''),
                (floor - 1, floor - 6, floor - 6, pinned, 'failed', 'registration floor'),
                (floor, floor, floor, pinned, 'failed', 'expected a nonempty'),
                (floor, 0, 0, (), 'failed', ''),
                (floor, floor - 5, floor - 6, pinned, 'failed', 'ran + pinned skips'),
                (floor, floor - 5, floor - 5, ['unapproved_skip'],
                 'failed', 'skipped but not pinned'),
            )
            for registered, selected, total, skipped, status, message in cases:
                with self.subTest(profile=profile, registered=registered, selected=selected,
                                  total=total, skipped=skipped), \
                        tempfile.TemporaryDirectory() as temporary, \
                        mock.patch.dict(os.environ, {'PINEFORGE_PRIVATE_FIXTURES': ''}):
                    cfg = ci_verify.build_config(
                        [profile, '--exclude-label', 'slow', '--build-dir', temporary],
                        stream_output=False)
                    driver = ci_verify.Driver(cfg)
                    driver.enforce_test_floor(
                        Completed(0, ctest_output(total, skipped)),
                        registered=registered, selected=selected,
                        excluded_names=frozenset(SCRIPTED_SLOW_FIXTURE_NAMES))
                    stage = next(item for item in driver.stages if item['name'] == 'ctest-exclusion')
                    self.assertEqual(stage['status'], status, stage)
                    if message:
                        self.assertIn(message, stage['error'])
                    self.assertNotIn('ctest-floor', [item['name'] for item in driver.stages])

    def test_green_the_d2_probe_shape_passes(self):
        # Control (a): the PR shape's own numbers. RED before the fix: exit 1,
        # 'but ran 587; not counted: 290 skipped'. The current fixture stays
        # above the registration floor, retaining five slow and 290 pinned rows.
        # Of the selected rows 290 skip and all others run.
        code, summary, _, build_dir = self.run_profile(
            'debug', ctest_registered=self.REGISTERED, ctest_labelled=5,
            ctest_rows=self.SELECTED, ctest_skipped=self.pinned_probe(290))
        self.assertEqual(code, 0, summary['failures'])
        self.assertIn('ctest-exclusion', stage_names(summary))
        self.assertEqual(summary['ctestRows'], self.SELECTED - 290)
        log = (build_dir / 'ci-logs' / 'ctest-exclusion.log').read_text()
        self.assertIn(str(self.SELECTED - 290), log)
        self.assertIn('290 pinned private-fixture rows skipping', log)

    def test_red_an_unpinned_skip_fails(self):
        # Control (b): one skipped row outside the pin is a failure even
        # though the arithmetic alone would tolerate it.
        code, summary, _, _ = self.run_profile(
            'debug', ctest_registered=self.REGISTERED, ctest_labelled=5, ctest_rows=self.SELECTED,
            ctest_skipped=self.pinned_probe(290) + ['test_row_not_pinned'])
        self.assertEqual(code, 1)
        self.assertIn('ctest-exclusion', failure_stages(summary))
        error = next(item['error'] for item in summary['failures']
                     if item['stage'] == 'ctest-exclusion')
        self.assertIn('test_row_not_pinned', error)
        self.assertIn('skipped but not pinned', error)

    def test_red_a_lost_public_row_fails(self):
        # Control (c): one public row fewer ran than the selection holds:
        # ran + pinned skips < selected.
        code, summary, _, _ = self.run_profile(
            'debug', ctest_registered=self.REGISTERED, ctest_labelled=5,
            ctest_rows=self.SELECTED - 1, ctest_skipped=self.pinned_probe(290))
        self.assertEqual(code, 1)
        self.assertIn('ctest-exclusion', failure_stages(summary))
        error = next(item['error'] for item in summary['failures']
                     if item['stage'] == 'ctest-exclusion')
        self.assertIn(str(self.SELECTED - 291), error)
        self.assertIn(f'selected {self.SELECTED}', error)

    def test_red_overlay_present_a_pinned_skip_fails_the_exclusion(self):
        # Control (d): with the overlay present every selected private-fixture
        # row must run, so a pinned skip fails both the private-fixtures rule
        # and the exclusion stage. The platform exception is not a fixture.
        with mock.patch.dict(os.environ, {'PINEFORGE_PRIVATE_FIXTURES': '1'}):
            code, summary, _, _ = self.run_profile(
                'debug', ctest_registered=self.REGISTERED, ctest_labelled=5,
                ctest_rows=self.SELECTED, ctest_skipped=self.pinned_probe(1))
        self.assertEqual(code, 1)
        self.assertIn('ctest-exclusion', failure_stages(summary))
        self.assertIn('ctest-private-fixtures', failure_stages(summary))

    def test_red_overlay_present_an_unpinned_skip_fails_the_exclusion(self):
        # Control (d) again: an unpinned skip is refused too while the
        # overlay is present (only the exclusion stage catches it).
        with mock.patch.dict(os.environ, {'PINEFORGE_PRIVATE_FIXTURES': '1'}):
            code, summary, _, _ = self.run_profile(
                'debug', ctest_registered=self.REGISTERED, ctest_labelled=5,
                ctest_rows=self.SELECTED, ctest_skipped=['test_native_live_websocket'])
        self.assertEqual(code, 1)
        self.assertEqual(failure_stages(summary), ['ctest-exclusion'])

    def test_green_the_floor_path_is_unchanged_without_the_flag(self):
        # Control (e): the release shape (no --exclude-label) never enters the
        # exclusion stage; the constant floor still governs it.
        pinned = self.pinned_probe(ci_verify.PRIVATE_FIXTURE_PROFILE_FLOORS['release'][1])
        code, summary, _, _ = DriverOrderingAndAggregation.run_profile(
            self, 'release', ctest_registered=ABSENT_FLOOR['release'],
            ctest_rows=FULL_FLOOR['release'], ctest_skipped=pinned)
        self.assertEqual(code, 0, summary['failures'])
        self.assertIn('ctest-floor', stage_names(summary))
        self.assertNotIn('ctest-exclusion', stage_names(summary))

    def test_red_an_unreadable_pin_fails_the_exclusion_closed(self):
        # The pin file speaks only while it carries PRIVATE_FIXTURE_ROW_COUNT
        # names: a truncated pin cannot clear the skips it lost.
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary)
            (source / 'tests').mkdir()
            (source / 'VERSION').write_text('0.0.0\n')
            rows = (ROOT / 'tests' / 'private_fixture_rows.txt').read_text().splitlines()
            (source / 'tests' / 'private_fixture_rows.txt').write_text(
                '\n'.join(rows[:len(rows) // 2]) + '\n')
            cfg = ci_verify.build_config(
                ['debug', '--exclude-label', 'slow', '--build-dir', str(source / 'build')],
                source=source, runner=default_runner, stream_output=False)
            driver = ci_verify.Driver(cfg)
            driver.enforce_test_floor(
                Completed(0, ctest_output(self.SELECTED, tuple(self.pinned_probe(2))), b''),
                registered=self.REGISTERED, selected=self.SELECTED,
                excluded_names=frozenset(SCRIPTED_SLOW_FIXTURE_NAMES))
        self.assertEqual([stage['status'] for stage in driver.stages], ['failed'])
        self.assertIn('a truncated pin cannot clear the rows it lost',
                      driver.stages[0]['error'])
        self.assertEqual(driver.stages[0]['name'], 'ctest-exclusion')


class LiveProfilesWithFixturesAbsent(unittest.TestCase):
    """X2: the required native-live job on a tree without the private fixtures.

    live-sanitizers and live-tsan run ONLY the runner/ rows and refuse every
    skip; without the overlay runner/ registers its pinned private-fixture
    placeholders and they SKIP, so the old rule failed the required
    native-live job of every public PR (.github/workflows/ci.yml's build
    gate). The branch accepts pinned skips outside the required e2e inventory;
    every skipped row must be a pinned private-fixture row. A required e2e
    skip, an unpinned skip, a not-run row and a disabled row still fail. With
    the overlay present the old rule stands: nothing may skip.
    """

    def run_profile(self, profile='live-sanitizers', extra=None, **exits):
        return DriverOrderingAndAggregation.run_profile(
            self, profile, extra=extra, **exits)

    def pinned_probe(self, count: int) -> list:
        # Required e2e rows must execute even when other pinned rows skip.
        pinned = sorted(ci_verify.private_fixture_rows(ROOT)
                        - ci_verify.runner_e2e_test_names(ROOT))
        self.assertGreaterEqual(len(pinned), count)
        return pinned[:count]

    def assert_live_population(self, summary, scripted):
        # Expected arithmetic and categories come from the command fixture's
        # input registry, never the Driver's discovery/accounting results.
        registry = set(scripted._live_registry())
        skipped = list(scripted.exits.get('ctest_skipped', ()))
        not_run = list(scripted.exits.get('ctest_not_run', ()))
        disabled = list(scripted.exits.get('ctest_disabled', ()))
        self.assertEqual(scripted.exits['ctest_registered'], len(registry))
        self.assertEqual(scripted.exits['ctest_rows'], len(registry))
        self.assertTrue(set(skipped + not_run + disabled) <= registry)
        executed = registry - set(skipped + not_run + disabled)
        self.assertEqual(summary['ctestRegistered'], len(registry))
        self.assertEqual(summary['ctestSelected'], len(registry))
        self.assertEqual(summary['ctestTotal'], len(registry) - len(disabled))
        self.assertEqual(summary['ctestRows'], len(executed))
        self.assertEqual(summary['ctestSkipped'], skipped)
        self.assertEqual(summary['ctestNotRun'], not_run)
        self.assertEqual(summary['ctestDisabled'], disabled)
        self.assertIn('ctestBuildResults', summary)
        results = summary['ctestBuildResults']
        self.assertEqual(results['selectedNames'], sorted(registry))
        self.assertEqual(results['ran'], sorted(executed))
        self.assertEqual(results['skipped'], sorted(skipped))
        self.assertEqual(results['notRun'], sorted(not_run))
        self.assertEqual(results['disabled'], sorted(disabled))
        return registry, executed

    def test_green_the_absent_runner_placeholders_skip_and_the_profile_passes(self):
        # Control (a): the public native-live shape. The runner/ tree
        # registers its 65 old pinned placeholders beside the required rows;
        # they skip and every named executable row runs.
        # The production floor stays 21.
        # Literal names transcribed from Scripted's base row declarations and
        # runner/CMakeLists.txt, including _pf_equivalence_probes and its cover
        # row; independent of discovery, results and runner_e2e_test_names().
        expected_executed = {
            'native_live_chart_calendar_e2e',
            'native_live_chart_input_e2e',
            'native_live_checkpoint_e2e',
            'native_live_e2e',
            'native_live_equivalence_e2e_bracket-trailing-activation-offset-path-01',
            'native_live_equivalence_e2e_order-entry-implicit-reversal-exit-01',
            'native_live_equivalence_e2e_order-harbor-stop-limit-01',
            'native_live_equivalence_e2e_order-keystone-limit-replace-01',
            'native_live_equivalence_e2e_order-stop-entry-touch-boundary-01',
            'native_live_equivalence_e2e_order-tranche-partial-market-close-01',
            'native_live_equivalence_e2e_pyramid-terrace-staged-entry-01',
            'native_live_equivalence_e2e_ta-rsi14-cross-50-01',
            'native_live_genuine_retry_e2e',
            'native_live_help',
            'native_live_ledger_behavior_e2e',
            'native_live_ratio_interval_e2e',
            'native_live_report_e2e',
            # expectation corrected: 31 -> 32, because the newly declared
            # native_live_requested_periods_e2e row joins the literal executable set.
            'native_live_requested_periods_e2e',
            'native_live_routing_e2e',
            'native_live_service_e2e',
            'native_live_startup_e2e',
            'native_live_stdin_idle_e2e',
            'native_live_trade_text_e2e',
            'native_live_websocket_e2e',
            'test_live_json',
            'test_native_example_batch',
            'test_native_example_selected',
            'test_native_live_equivalence_split',
            'test_native_live_routing',
            'test_native_live_startup',
            'test_native_live_store',
            'test_native_live_websocket',
        }
        pinned = self.pinned_probe(65)
        # expectation corrected: 31 -> 32, because the newly declared
        # native_live_requested_periods_e2e row adds one executable.
        self.assertEqual(len(expected_executed), 32)
        # expectation corrected: 96 -> 97, because the newly declared
        # native_live_requested_periods_e2e row adds one registered/input row.
        code, summary, scripted, build_dir = self.run_profile(
            'live-sanitizers', ctest_registered=97, ctest_rows=97,
            ctest_skipped=pinned)
        registry, _ = self.assert_live_population(summary, scripted)
        self.assertEqual(registry - set(pinned), expected_executed)
        expected_count = len(registry - set(pinned))
        self.assertEqual(code, 0, summary['failures'])
        self.assertEqual(failure_stages(summary), [])
        # expectation corrected: 96 -> 97, because the newly declared
        # native_live_requested_periods_e2e row is registered.
        self.assertEqual(summary['ctestRegistered'], 97)
        # expectation corrected: 96 -> 97, because the newly declared
        # native_live_requested_periods_e2e row contributes to CTest's total.
        self.assertEqual(summary['ctestTotal'], 97)
        self.assertEqual(summary['ctestRows'], expected_count)
        self.assertEqual(LIVE_SANITIZERS_MIN_TESTS, 21)
        self.assertEqual(summary['minTests'], 21)
        self.assertGreaterEqual(summary['ctestRows'], 21)
        self.assertEqual(len(summary['ctestSkipped']), 65)
        self.assertEqual(summary['ctestSkipped'], pinned)
        results = summary['ctestBuildResults']
        self.assertEqual(results['ran'], sorted(expected_executed))
        self.assertEqual(results['skipped'], pinned)
        self.assertNotIn('live-test-skips', failure_stages(summary))
        self.assertIn('live-test-skips', stage_names(summary))
        log = (build_dir / 'ci-logs' / 'live-test-skips.log').read_text()
        self.assertIn('65 pinned private-fixture rows skipping', log)

        # The native four-row override control is a different population.
        # Pin both sides of the boundary on this same 97-name registry,
        # retaining every executable name and all 65 pinned skips.
        for minimum, expected_code, stages in (
                (expected_count, 0, []),
                (expected_count + 1, 1, ['ctest-floor'])):
            with self.subTest(min_tests=minimum):
                code, summary, scripted, _ = self.run_profile(
                    'live-sanitizers', extra=['--min-tests', str(minimum)],
                    ctest_registered=len(registry), ctest_rows=len(registry),
                    ctest_skipped=pinned)
                boundary_registry, boundary_executed = self.assert_live_population(
                    summary, scripted)
                self.assertEqual(boundary_registry, registry)
                self.assertEqual(boundary_executed, expected_executed)
                self.assertEqual(summary['ctestBuildResults']['ran'], sorted(expected_executed))
                self.assertEqual(summary['ctestSkipped'], pinned)
                self.assertEqual(summary['minTests'], minimum)
                self.assertEqual(code, expected_code, summary['failures'])
                self.assertEqual(failure_stages(summary), stages)
                if expected_code:
                    self.assertIn(
                        f'ctest ran {expected_count} rows, below the floor of {minimum} '
                        'for the live-sanitizers profile',
                        summary['failures'][0]['error'])

    def test_red_an_unpinned_runner_skip_fails(self):
        # Control (b): one skipped row outside the pin is a failure, even
        # though the arithmetic alone would tolerate it.
        pinned = self.pinned_probe(65)
        # expectation corrected: 97 -> 98, because the newly declared
        # native_live_requested_periods_e2e row adds one executable beside the
        # 65 pinned skips and one unpinned skip.
        code, summary, scripted, _ = self.run_profile(
            'live-sanitizers', ctest_registered=98, ctest_rows=98,
            ctest_skipped=pinned + ['test_unpinned_runner_row'])
        self.assert_live_population(summary, scripted)
        self.assertEqual(code, 1)
        self.assertEqual(failure_stages(summary), ['live-test-skips'])
        error = next(item['error'] for item in summary['failures']
                     if item['stage'] == 'live-test-skips')
        self.assertIn('test_unpinned_runner_row', error)
        self.assertIn('not pinned private-fixture placeholders', error)

    def test_only_off_x86_linux_may_the_row_of_its_export_be_skipped(self):
        row = ci_verify.X86_LINUX_RUNNER_SKIP
        runner = (ROOT / 'runner' / 'CMakeLists.txt').read_text()
        self.assertIn(f'set_tests_properties({row} PROPERTIES TIMEOUT 0 SKIP_RETURN_CODE 77)', runner)
        pinned = self.pinned_probe(65)
        self.assertNotIn(row, pinned)
        said = f'{row} leaves itself out here, it runs on x86 Linux alone'
        for x86, others in ((False, []), (True, []), (False, ['test_unpinned_runner_row'])):
            count = 98 + len(others)
            with self.subTest(x86=x86, others=others), mock.patch.object(
                    ci_verify, 'on_x86_linux', return_value=x86):
                code, summary, _, build_dir = self.run_profile(
                    'live-sanitizers', ctest_registered=count, ctest_rows=count,
                    ctest_skipped=pinned + [row] + others)
                if x86 or others:
                    self.assertEqual(code, 1)
                    self.assertEqual(failure_stages(summary), ['live-test-skips'])
                    self.assertIn(row if x86 else others[0], summary['failures'][0]['error'])
                else:
                    self.assertEqual(code, 0, summary['failures'])
                    log = (build_dir / 'ci-logs' / 'live-test-skips.log').read_text()
                    self.assertIn('65 pinned private-fixture rows skipping', log)
                    self.assertIn(said, log)

    def test_red_a_not_run_row_fails_with_the_pinned_skips(self):
        # Control (c): a row CTest could not start is refused beside the
        # pinned skips -- the acceptance covers skips, nothing else.
        pinned = self.pinned_probe(65)
        # expectation corrected: 97 -> 98, because the newly declared
        # native_live_requested_periods_e2e row adds one executable beside the
        # extra not-run row and 65 pinned skips.
        code, summary, scripted, _ = self.run_profile(
            'live-sanitizers', ctest_registered=98, ctest_rows=98,
            ctest_skipped=pinned, ctest_not_run=['test_live_not_run_row'])
        self.assert_live_population(summary, scripted)
        self.assertEqual(code, 1)
        self.assertEqual(failure_stages(summary),
                         ['ctest-build-accounting', 'live-test-skips'])
        self.assertEqual(summary['failures'][0]['error'],
                         'selected build contains not-run or disabled rows')
        self.assertEqual(summary['failures'][1]['error'],
                         'live-sanitizers cannot accept skipped, disabled or unreadable rows')
        error = next(item['error'] for item in summary['failures']
                     if item['stage'] == 'live-test-skips')
        self.assertIn('cannot accept skipped, disabled or unreadable rows', error)

    def test_red_a_disabled_row_fails_with_the_pinned_skips(self):
        # Control (c) again, for the disabled list: CTest leaves it out of its
        # own count. Named build accounting and the live skip rule both
        # deliberately refuse the disabled result, with no population mismatch.
        pinned = self.pinned_probe(65)
        # expectation corrected: 97 -> 98, because the newly declared
        # native_live_requested_periods_e2e row joins the registry beside the disabled
        # name; CTest's total remains registered minus disabled.
        code, summary, scripted, _ = self.run_profile(
            'live-sanitizers', ctest_registered=98, ctest_rows=98,
            ctest_skipped=pinned, ctest_disabled=['test_live_disabled_row'])
        self.assert_live_population(summary, scripted)
        self.assertEqual(code, 1)
        self.assertEqual(failure_stages(summary),
                         ['ctest-build-accounting', 'live-test-skips'])
        self.assertEqual(summary['failures'][0]['error'],
                         'selected build contains not-run or disabled rows')
        self.assertEqual(summary['failures'][1]['error'],
                         'live-sanitizers cannot accept skipped, disabled or unreadable rows')

    def test_red_overlay_present_a_pinned_skip_still_fails(self):
        # Control (d): with the overlay present the old rule stands -- every
        # runner row must run -- so a pinned row that skips fails on the
        # private-fixtures rule and on this one.
        pinned = self.pinned_probe(1)
        # expectation corrected: 32 -> 33, because the newly declared
        # native_live_requested_periods_e2e row adds one executable beside the
        # one pinned skip in this control.
        with mock.patch.dict(os.environ, {'PINEFORGE_PRIVATE_FIXTURES': '1'}):
            code, summary, scripted, _ = self.run_profile(
                'live-sanitizers', ctest_registered=33, ctest_rows=33,
                ctest_skipped=pinned)
        self.assert_live_population(summary, scripted)
        self.assertEqual(code, 1)
        self.assertEqual(failure_stages(summary),
                         ['ctest-private-fixtures', 'live-test-skips'])
        self.assertIn(pinned[0], summary['failures'][0]['error'])
        error = next(item['error'] for item in summary['failures']
                     if item['stage'] == 'live-test-skips')
        self.assertIn('cannot accept skipped', error)

    def test_green_live_tsan_carries_the_same_rule(self):
        # The rule keys on the profile SET: live-tsan accepts the pinned
        # placeholders the same way.
        pinned = self.pinned_probe(65)
        # expectation corrected: 96 -> 97, because the 65 skips sit beside
        # all 32 named runner rows, native_live_requested_periods_e2e among them.
        code, summary, scripted, _ = self.run_profile(
            'live-tsan', ctest_registered=97, ctest_rows=97, ctest_skipped=pinned)
        self.assertEqual(code, 0, summary['failures'])
        self.assertEqual(failure_stages(summary), [])
        self.assert_live_population(summary, scripted)
        self.assertIn('live-test-skips', stage_names(summary))

    def test_required_equivalence_skip_fails_even_when_other_rows_cover_the_floor(self):
        # Inventory membership and a healthy total cannot substitute for this
        # required driver's execution, even though its skip is a pinned one.
        probes = driver_probes((ROOT / 'tests' / 'native_live_equivalence_e2e.py').read_text())
        for profile in ci_verify.LIVE_ONLY_PROFILES:
            for probe in probes:
                name = 'native_live_equivalence_e2e_' + probe
                with self.subTest(profile=profile, probe=probe):
                    # expectation corrected: 31 -> 32, because the newly declared
                    # native_live_requested_periods_e2e row joins the registry that
                    # both profiles use, including the skipped row.
                    code, summary, scripted, _ = self.run_profile(
                        profile, ctest_registered=32, ctest_rows=32,
                        ctest_skipped=[name])
                    self.assert_live_population(summary, scripted)
                    self.assertEqual(code, 1)
                    self.assertEqual(failure_stages(summary), ['live-test-skips'])
                    error = next(item['error'] for item in summary['failures']
                                 if item['stage'] == 'live-test-skips')
                    self.assertIn('required runner e2e rows skipped', error)
                    self.assertIn(name, error)

    def test_the_native_profile_is_not_under_this_rule(self):
        # Control (e): the native profile runs runner rows too but is not a
        # live-only profile; its shape is unchanged -- the runner-skip rule
        # adds no stage there (and with the overlay absent its own rules are
        # the floor's, which this profile declares none of).
        pinned = self.pinned_probe(1)
        code, summary, _, _ = self.run_profile(
            'native', ctest_registered=1003, ctest_rows=1003,
            ctest_skipped=pinned)
        self.assertEqual(code, 0, summary['failures'])
        self.assertNotIn('live-test-skips', stage_names(summary))
        self.assertNotIn('ctest-floor', stage_names(summary))


class FloorDocsPointAtTheTable(unittest.TestCase):
    """N3: the floors have ONE source, and the prose says where it is.

    KERNEL_MIN_TESTS / RELEASE_MIN_TESTS were a dead second copy: the
    --min-tests help quoted 325 and 895 (false), and six doc places told
    contributors to raise the constants. The two names are now plain
    module-level integer literals that the table references (the campaign's
    proof kit reads each one from the tree as a single line), and this
    control fails when the help text or a doc place goes back to a number of
    its own, or when the literals and the table move apart.
    """

    STALE_INSTRUCTIONS = (
        'raise the floor in the same commit',
        'Raise the constant when a row lands',
        'Adding rows means raising the floor',
        'raise the floor',
    )
    DOC_PLACES = ('CONTRIBUTING.md', 'docs/pages/contributing-llm.md',
                  'docs/pages/native-engine.md', 'docs/ci.md')
    # ci-post.yml runs smoke legs only since 2026-11-13: it names no profile floor.

    def test_ci_documentation_pins_the_combined_profile_floors(self):
        # expectation corrected: 952/368, 643/337 and 909/900/1005/928 -> read from ci_verify.py, because the page and this pin kept the floors from before three rows were removed.
        text, ex = (ROOT / 'docs/ci.md').read_text(), ci_verify.EXCLUDED_REGISTERED_MIN
        (rel, rel_pin), (ker, ker_pin) = (ci_verify.PRIVATE_FIXTURE_PROFILE_FLOORS[name] for name in ('release', 'kernel'))
        rel_abs, ker_abs, live = rel - rel_pin, ker - ker_pin, ci_verify.LIVE_SANITIZERS_MIN_TESTS
        table = re.findall(
            r'^\| `(release|kernel)` \| (\d+) \| (\d+) \| (\d+) / (\d+) \|$', text, re.MULTILINE)
        self.assertEqual(table, [('release', *(str(n) for n in (rel, rel_abs, rel, rel))),
                                 ('kernel', *(str(n) for n in (ker, ker_abs, ker, ker)))])
        self.assertIn(f'Every shard reports the same **undivided** `minTests`: Release {rel} with the\n'
                      f'overlay or {rel_abs} without it ({rel_pin} pinned placeholders), kernel {ker} with the\n'
                      f'overlay or {ker_abs} without it ({ker_pin} pinned placeholders).', text)
        self.assertIn(f'floor itself remains fixed at {rel_abs}/{ker_abs} absent or {rel}/{ker} present', text)
        self.assertIn(f'numbers above ({rel_abs}\nand {ker_abs} rows absent, {rel} and {ker}', text)
        self.assertIn(f"at least {ex['debug']} registered rows for `debug`, {ex['sanitizers']} for `sanitizers`", text)
        self.assertIn(f"`EXCLUDED_REGISTERED_MIN` holds {ex['debug']} for `debug`, {ex['sanitizers']}\nfor `sanitizers` and "
                      f"{ex['native']} for `native`, and {ex['release']} for `release` and {ex['kernel']}\n", text)
        self.assertIn(f'run floors in the table above ({rel} and {ker} with the overlay present, {rel_abs} and\n'
                      f'{ker_abs} absent)', text)
        total, terms = re.search(r'native PR registration floor is (\d+): ([^.]*)\.', text).groups()
        self.assertEqual([int(total), sum(int(s + n) for s, n in re.findall(r'(?:^|([+-]) )(\d+)', terms))], [ex['native']] * 2)
        self.assertIn(f'live-only floors stay {live} ({live - 1} without transport.cpp)', text)

    def test_the_two_names_are_literals_the_table_references(self):
        # AST teeth, in the direction the tree now fixes: the right-hand sides
        # must be plain integer literals (CORE's proof kit reads each from the
        # tree as one line), and the table's `full` entries must reference the
        # NAMES -- writing a number into the table, or deriving a name from it,
        # fails here.
        module = ast.parse((ROOT / 'scripts' / 'ci_verify.py').read_text())
        assigned, table = {}, None
        for node in module.body:
            if isinstance(node, ast.Assign) and len(node.targets) == 1:
                target = node.targets[0]
                if not isinstance(target, ast.Name):
                    continue
                if target.id in ('KERNEL_MIN_TESTS', 'RELEASE_MIN_TESTS'):
                    assigned[target.id] = node.value
                elif target.id == 'PRIVATE_FIXTURE_PROFILE_FLOORS':
                    table = node.value
        self.assertEqual(set(assigned), {'KERNEL_MIN_TESTS', 'RELEASE_MIN_TESTS'})
        for name, value in assigned.items():
            with self.subTest(name=name):
                self.assertIsInstance(value, ast.Constant)
                self.assertIsInstance(value.value, int)
                self.assertEqual(value.value, {
                    # Six public table rows left the source build.
                    'RELEASE_MIN_TESTS': 904, 'KERNEL_MIN_TESTS': 326,
                }[name])
        self.assertIsInstance(table, ast.Dict)
        entries = {}
        for key, value in zip(table.keys, table.values):
            self.assertIsInstance(key, ast.Constant)
            self.assertIsInstance(value, ast.Tuple)
            entries[key.value] = value.elts[0]
        self.assertEqual(set(entries), {'release', 'kernel'})
        self.assertEqual(sorted(node.id for node in entries.values()),
                         ['KERNEL_MIN_TESTS', 'RELEASE_MIN_TESTS'])
        self.assertEqual(ci_verify.KERNEL_MIN_TESTS,
                         ci_verify.PRIVATE_FIXTURE_PROFILE_FLOORS['kernel'][0])
        self.assertEqual(ci_verify.RELEASE_MIN_TESTS,
                         ci_verify.PRIVATE_FIXTURE_PROFILE_FLOORS['release'][0])

    def test_the_help_text_names_the_table_and_no_stale_number(self):
        result = subprocess.run(
            [sys.executable, '-B', str(ROOT / 'scripts' / 'ci_verify.py'), '--help'],
            capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('PRIVATE_FIXTURE_PROFILE_FLOORS', result.stdout)
        self.assertNotIn('defaults to 325', result.stdout)
        self.assertNotIn('895', result.stdout)

    def test_every_doc_place_points_at_the_table(self):
        for rel in self.DOC_PLACES:
            text = (ROOT / rel).read_text()
            with self.subTest(place=rel):
                self.assertIn('PRIVATE_FIXTURE_PROFILE_FLOORS', text)
                for stale in self.STALE_INSTRUCTIONS:
                    self.assertNotIn(stale, text)
        for rel in ('docs/pages/contributing-llm.md', 'docs/pages/native-engine.md',
                    'CONTRIBUTING.md', '.github/workflows/ci.yml', '.github/workflows/ci-post.yml'):
            with self.subTest(place=rel):
                text = (ROOT / rel).read_text()
                self.assertNotIn('KERNEL_MIN_TESTS', text)
                self.assertNotIn('RELEASE_MIN_TESTS', text)


class ExamplesAssertLive(unittest.TestCase):
    run_profile = DriverOrderingAndAggregation.run_profile

    def test_ndebug_follows_the_compiler_reading_order(self):
        for argv, defined in (
                ([], False),
                (['-O3', '-DNDEBUG'], True),
                (['-O3', '-DNDEBUG', '-ffp-contract=off', '-UNDEBUG'], False),
                (['-UNDEBUG', '-DNDEBUG'], True),
                (['-D', 'NDEBUG'], True),
                (['-D', 'NDEBUG', '-U', 'NDEBUG'], False),
                (['-DNDEBUG=1'], True),
                (['-DNDEBUG_EXTRA', '-UNDEBUGGING'], False)):
            with self.subTest(argv=argv):
                self.assertEqual(ci_verify.ndebug_defined(argv), defined)

    # The profiles that compile an examples/native source -- the examples
    # (release, kernel) or the live runner's two MODULE builds of example
    # sources (kernel, native) -- and the targets the scripted configure
    # compiles from them.
    ASSERT_LIVE_TARGETS = {
        'release': ['example_hello_kernel', 'example_hello_kernel_c'],
        'kernel': ['example_hello_kernel', 'example_hello_kernel_c',
                   'native_market_example', 'native_selected_example'],
        'native': ['native_market_example', 'native_selected_example'],
    }

    def test_every_example_compiled_with_assert_live_passes_before_the_build(self):
        # expectation corrected: the stage ran in release and kernel and read
        # the example_* targets alone ('all 2 example targets: ...'; the
        # runner's MODULE builds of two example sources kept NDEBUG and were
        # not counted) -> it runs in every profile that compiles an
        # examples/native source, native included, and counts those modules,
        # because runner/CMakeLists.txt now gives them -UNDEBUG too (lane E4,
        # item 2).
        for profile, targets in self.ASSERT_LIVE_TARGETS.items():
            with self.subTest(profile=profile):
                code, summary, _, build_dir = self.run_profile(profile)
                self.assertEqual(code, 0, summary['failures'])
                names = stage_names(summary)
                self.assertLess(names.index('profile-options'),
                                names.index('examples-assert-live'))
                self.assertLess(names.index('examples-assert-live'), names.index('build'))
                log = (build_dir / 'ci-logs' / 'examples-assert-live.log').read_text()
                self.assertIn(f'all {len(targets)} targets built from examples/native sources: '
                              + ', '.join(targets), log)

    def test_an_example_compiled_with_ndebug_fails_before_the_build(self):
        # The mutation the stage exists for: one compile of an example source
        # without -UNDEBUG after Release's -DNDEBUG -- an example_* target, or
        # a live-runner module built from one (lane E4, item 2).
        for profile, target in (('release', 'example_hello_kernel_c'),
                                ('kernel', 'example_hello_kernel_c'),
                                ('kernel', 'native_market_example'),
                                ('native', 'native_selected_example')):
            with self.subTest(profile=profile, target=target):
                code, summary, scripted, _ = self.run_profile(profile, example_ndebug=target)
                self.assertEqual(code, 1)
                self.assertEqual(failure_stages(summary), ['examples-assert-live'])
                self.assertNotIn('build', scripted.names())
                self.assertIn(f'NDEBUG stays defined in the compile of {target}, so',
                              summary['failures'][0]['error'])

    def test_the_stage_fails_closed_without_example_compile_commands(self):
        # expectation corrected: 'no example_* compile command' -> 'no compile
        # of an examples/native source', because the stage reads every compile
        # of an example source, the runner's modules included, and fails
        # closed only when there is none (lane E4, item 2).
        for profile in ('kernel', 'native'):
            for mode, needle in (('absent', 'compile_commands.json missing'),
                                 ('none', 'no compile of an examples/native source')):
                with self.subTest(profile=profile, mode=mode):
                    code, summary, scripted, _ = self.run_profile(
                        profile, example_commands=mode)
                    self.assertEqual(code, 1)
                    self.assertEqual(failure_stages(summary), ['examples-assert-live'])
                    self.assertIn(needle, summary['failures'][0]['error'])
                    self.assertNotIn('build', scripted.names())

    def test_profiles_that_compile_no_example_source_do_not_run_the_stage(self):
        # expectation corrected: ('debug', 'sanitizers', 'native') ->
        # ('debug', 'sanitizers'), because the native profile builds the live
        # runner's two modules from examples/native sources and now runs the
        # stage (lane E4, item 2).
        for profile in ('debug', 'sanitizers'):
            with self.subTest(profile=profile):
                code, summary, _, _ = self.run_profile(profile)
                self.assertEqual(code, 0, summary['failures'])
                self.assertNotIn('examples-assert-live', stage_names(summary))


class StaleBinaries(unittest.TestCase):
    """stale-binaries holds each archive against the files its own compiles read.

    Until lane E4 it held libpineforge.a against every file under src/,
    include/ and CMakeLists.txt, so the kernel profile, whose archives never
    compile src/source/ or src/compat/pine/, failed after any edit there
    (lane P7's report), and every profile failed after an edit to a header
    only examples or tests include. A synthetic tree pins the reading; the
    driver rows pin the wiring.
    """
    run_profile = DriverOrderingAndAggregation.run_profile
    FILES = {
        'CMakeLists.txt': 'project(fixture)\n',
        'include/pineforge/kernel.hpp':
            '#pragma once\n#include "pineforge/detail.hpp"\n#include <vector>\n'
            '#include <pineforge/version.h>\n',
        'include/pineforge/detail.hpp': '#pragma once\n',
        'include/pineforge/module.hpp': '#pragma once\n#include "pineforge/kernel.hpp"\n',
        'include/pineforge/source/adapter.hpp': '#pragma once\n#include "pineforge/kernel.hpp"\n',
        'src/kernel.cpp': '#include "pineforge/kernel.hpp"\n#include "local.hpp"\n',
        'src/local.hpp': '#pragma once\n',
        'src/source/adapter.cpp': '#include "pineforge/source/adapter.hpp"\n',
    }
    KERNEL_UNITS = ('src/kernel.cpp',)
    ALL_UNITS = ('src/kernel.cpp', 'src/source/adapter.cpp')

    def fixture(self, units_of: dict) -> tuple[Path, Path]:
        """A source tree and a build tree whose compile database compiles
        units_of[target] into lib/lib<target>.a, each archive built after
        every source file."""
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name).resolve()
        source, build = root / 'source', root / 'build'
        for rel, text in self.FILES.items():
            path = source / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text)
            os.utime(path, (1000, 1000))
        entries = []
        for target, units in units_of.items():
            for unit in units:
                obj = f'CMakeFiles/{target}.dir/{unit}.o'
                entries.append({
                    'directory': str(build), 'file': str(source / unit), 'output': obj,
                    'command': f'c++ -I{source}/include -I{build}/include -I{source}/src '
                               f'-isystem /usr/include -O2 -o {obj} -c {source / unit}'})
            archive = build / 'lib' / f'lib{target}.a'
            archive.parent.mkdir(parents=True, exist_ok=True)
            archive.write_bytes(b'!<arch>\n')
            os.utime(archive, (2000, 2000))
        (build / 'compile_commands.json').write_text(json.dumps(entries))
        return source, build

    @staticmethod
    def edit(source: Path, *files: str) -> None:
        for rel in files:
            os.utime(source / rel, (3000, 3000))

    @staticmethod
    def stale(source: Path, build: Path, target: str) -> list[str]:
        return ci_verify.stale_archive_sources(source, build / 'lib' / f'lib{target}.a')

    def test_a_kernel_only_archive_ignores_what_it_never_compiles(self):
        # The kernel profile, where libpineforge.a is the kernel alone.
        source, build = self.fixture({'pineforge': self.KERNEL_UNITS})
        self.edit(source, 'src/source/adapter.cpp', 'include/pineforge/source/adapter.hpp',
                  'include/pineforge/module.hpp', 'CMakeLists.txt')
        self.assertEqual(self.stale(source, build, 'pineforge'), [])

    def test_every_file_the_archive_compiles_is_held_against_it(self):
        # A unit, a header reached through another header, and a "quoted"
        # header found beside the file that includes it.
        for edited in ('src/kernel.cpp', 'include/pineforge/detail.hpp', 'src/local.hpp'):
            with self.subTest(edited=edited):
                source, build = self.fixture({'pineforge': self.KERNEL_UNITS})
                self.edit(source, edited)
                self.assertEqual(self.stale(source, build, 'pineforge'), [edited])

    def test_each_archive_is_held_against_its_own_compiles(self):
        # The default build: libpineforge.a compiles the source layer too,
        # libpineforge_kernel.a never does.
        source, build = self.fixture({'pineforge': self.ALL_UNITS,
                                      'pineforge_kernel': self.KERNEL_UNITS})
        self.edit(source, 'include/pineforge/source/adapter.hpp', 'include/pineforge/module.hpp')
        self.assertEqual(self.stale(source, build, 'pineforge'),
                         ['include/pineforge/source/adapter.hpp'])
        self.assertEqual(self.stale(source, build, 'pineforge_kernel'), [])

    def test_a_header_generated_into_the_build_tree_is_an_input(self):
        # CMake writes pineforge/version.h into the build tree; kernel.hpp
        # reaches it through -I<build>/include, wherever that tree lives.
        # Outside both trees (the standard library) nothing is followed.
        source, build = self.fixture({'pineforge': self.KERNEL_UNITS})
        generated = build / 'include' / 'pineforge' / 'version.h'
        generated.parent.mkdir(parents=True)
        generated.write_text('#define PINEFORGE_GIT_SHA "0000000"\n')
        os.utime(generated, (1000, 1000))
        self.assertIn(generated, ci_verify.archive_inputs(source, build, 'pineforge'))
        self.assertEqual(self.stale(source, build, 'pineforge'), [])
        os.utime(generated, (3000, 3000))
        self.assertEqual(self.stale(source, build, 'pineforge'), [str(generated)])

    def test_the_inputs_are_the_units_and_the_headers_they_reach_in_the_tree(self):
        source, build = self.fixture({'pineforge': self.ALL_UNITS})
        inputs = ci_verify.archive_inputs(source, build, 'pineforge')
        self.assertEqual([str(path.relative_to(source)) for path in inputs], [
            'include/pineforge/detail.hpp', 'include/pineforge/kernel.hpp',
            'include/pineforge/source/adapter.hpp', 'src/kernel.cpp', 'src/local.hpp',
            'src/source/adapter.cpp'])

    def test_it_fails_closed_when_it_cannot_list_an_archive_inputs(self):
        source, build = self.fixture({'pineforge_kernel': self.KERNEL_UNITS})
        (build / 'lib' / 'libpineforge.a').write_bytes(b'!<arch>\n')
        with self.assertRaisesRegex(RuntimeError, 'no compile command of target pineforge$'):
            self.stale(source, build, 'pineforge')
        (build / 'compile_commands.json').unlink()
        with self.assertRaisesRegex(RuntimeError, 'compile_commands.json missing'):
            self.stale(source, build, 'pineforge_kernel')
        with self.assertRaisesRegex(RuntimeError, 'did not produce'):
            self.stale(source, build, 'pineforge_live_support')

    def test_every_profile_holds_both_archives_after_the_build(self):
        for profile in PROFILES:
            with self.subTest(profile=profile):
                code, summary, _, build_dir = self.run_profile(profile)
                self.assertEqual(code, 0, summary['failures'])
                names = stage_names(summary)
                self.assertLess(names.index('build'), names.index('stale-binaries'))
                self.assertIn('libpineforge.a and libpineforge_kernel.a are newer than every '
                              'file', (build_dir / 'ci-logs' / 'stale-binaries.log').read_text())

    def test_a_stale_archive_fails_the_stage_before_ctest(self):
        for name in ('libpineforge.a', 'libpineforge_kernel.a'):
            with self.subTest(archive=name):
                code, summary, scripted, _ = self.run_profile('kernel', stale_archive=name)
                self.assertEqual(code, 1)
                self.assertEqual(failure_stages(summary), ['stale-binaries'])
                error = summary['failures'][0]['error']
                self.assertTrue(error.startswith(f'{name} predates '), error)
                self.assertIn('src/matrix.cpp', error)
                self.assertNotIn('ctest', scripted.names())

    def test_a_build_without_the_archive_compiles_fails_closed(self):
        code, summary, scripted, _ = self.run_profile('release', library_commands='none')
        self.assertEqual(code, 1)
        self.assertEqual(failure_stages(summary), ['stale-binaries'])
        self.assertIn('no compile command of target pineforge', summary['failures'][0]['error'])
        self.assertNotIn('ctest', scripted.names())


class ReceiptRecipe(unittest.TestCase):
    """check_abi_receipt_skips.py --prepare, the recipe for a plain build tree
    (CLAUDE.md, docs/ci.md), prepares the six providers exactly as ci_verify
    does, so a tree prepared by hand is one ci_verify would reuse."""
    run_profile = DriverOrderingAndAggregation.run_profile

    def test_the_recipe_prepares_every_provider_with_ci_verify_argv(self):
        code, summary, scripted, build_dir = self.run_profile('release')
        self.assertEqual(code, 0, summary['failures'])
        prepared = [argv for argv in scripted.calls
                    if any(Path(part).name == 'prepare_settlement_cpp_abi_base.py'
                           for part in argv)]
        self.assertEqual(prepared, [
            check_abi_receipt_skips.prepare_argv(ROOT, build_dir.resolve(), role, 2)
            for role in check_abi_receipt_skips.PROVIDER_ROLES])

class DiagnosticsCollection(unittest.TestCase):
    def collect(self, build: Path, output: Path, profile='release') -> None:
        env = os.environ.copy()
        env.pop('GITHUB_STEP_SUMMARY', None)
        result = subprocess.run(
            [sys.executable, str(ROOT / 'scripts/collect_ci_diagnostics.py'),
             '--build-dir', str(build), '--profile', profile, '--output', str(output)],
            capture_output=True, text=True, env=env)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_live_sanitizers_retain_runner_last_test_log_separately(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            build = root / 'build'
            logs = {'Testing/Temporary/LastTest.log': 'engine CTest output\n',
                    'runner/Testing/Temporary/LastTest.log': 'runner ASan/UBSan output\n'}
            for relative, content in logs.items():
                path = build / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(content)
            output = root / 'diagnostics'
            self.collect(build, output, profile='live-sanitizers')
            self.assertEqual((output / 'LastTest.log').read_text(),
                             logs['Testing/Temporary/LastTest.log'])
            self.assertEqual((output / 'runner-LastTest.log').read_text(),
                             logs['runner/Testing/Temporary/LastTest.log'])
            missing = json.loads((output / 'missing.json').read_text())
            self.assertFalse(set(logs) & set(missing))

    def test_v13_provider_diagnostics_survive_without_binaries(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            provider = root / 'build/native-abi-v13'
            provider.mkdir(parents=True)
            files = {
                'receipt.json': json.dumps({'commit': V13_COMMIT, 'archiveSha256': 'a' * 64}),
                'configure.log': 'v13 provider configured\n',
                'build.log': 'v13 provider built\n',
            }
            for name, content in files.items():
                (provider / name).write_text(content)
            (provider / 'libpineforge.a').write_bytes(b'!<arch>\nexcluded library\n')
            (provider / 'source.tar').write_bytes(b'excluded source archive\n')
            output = root / 'diagnostics'
            self.collect(root / 'build', output)
            for name, content in files.items():
                self.assertEqual((output / ('native-abi-v13-' + name)).read_text(), content)
            missing = json.loads((output / 'missing.json').read_text())
            self.assertFalse(any(name.startswith('native-abi-v13/') for name in missing))
            retained = [path.name for path in output.rglob('*') if path.is_file()]
            self.assertNotIn('libpineforge.a', retained)
            self.assertNotIn('source.tar', retained)

    def test_failed_v13_preparation_retains_partial_logs_and_records_missing_receipt(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            provider = root / 'build/native-abi-v13'
            provider.mkdir(parents=True)
            (provider / 'configure.log').write_text('v13 configure failure details\n')
            output = root / 'diagnostics'
            self.collect(root / 'build', output)
            self.assertEqual((output / 'native-abi-v13-configure.log').read_text(),
                             'v13 configure failure details\n')
            missing = json.loads((output / 'missing.json').read_text())
            self.assertIn('native-abi-v13/receipt.json', missing)
            self.assertIn('native-abi-v13/build.log', missing)
            self.assertNotIn('native-abi-v13/configure.log', missing)

    def test_v14_provider_diagnostics_survive_without_binaries(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            provider = root / 'build/native-abi-v14'
            provider.mkdir(parents=True)
            files = {
                'receipt.json': json.dumps({'commit': V14_COMMIT, 'archiveSha256': 'a' * 64}),
                'configure.log': 'v14 provider configured\n',
                'build.log': 'v14 provider built\n',
            }
            for name, content in files.items():
                (provider / name).write_text(content)
            (provider / 'libpineforge.a').write_bytes(b'!<arch>\nexcluded library\n')
            (provider / 'source.tar').write_bytes(b'excluded source archive\n')
            output = root / 'diagnostics'
            self.collect(root / 'build', output)
            for name, content in files.items():
                self.assertEqual((output / ('native-abi-v14-' + name)).read_text(), content)
            missing = json.loads((output / 'missing.json').read_text())
            self.assertFalse(any(name.startswith('native-abi-v14/') for name in missing))
            retained = [path.name for path in output.rglob('*') if path.is_file()]
            self.assertNotIn('libpineforge.a', retained)
            self.assertNotIn('source.tar', retained)

    def test_failed_v14_preparation_retains_partial_logs_and_records_missing_receipt(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            provider = root / 'build/native-abi-v14'
            provider.mkdir(parents=True)
            (provider / 'configure.log').write_text('v14 configure failure details\n')
            output = root / 'diagnostics'
            self.collect(root / 'build', output)
            self.assertEqual((output / 'native-abi-v14-configure.log').read_text(),
                             'v14 configure failure details\n')
            missing = json.loads((output / 'missing.json').read_text())
            self.assertIn('native-abi-v14/receipt.json', missing)
            self.assertIn('native-abi-v14/build.log', missing)
            self.assertNotIn('native-abi-v14/configure.log', missing)

    def test_v15_frozen_provider_diagnostics_survive_without_binaries(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            provider = root / 'build/native-abi-v15-frozen'
            provider.mkdir(parents=True)
            files = {
                'receipt.json': json.dumps({'commit': V15_FROZEN_COMMIT, 'archiveSha256': 'a' * 64}),
                'configure.log': 'frozen v15 provider configured\n',
                'build.log': 'frozen v15 provider built\n',
            }
            for name, content in files.items():
                (provider / name).write_text(content)
            (provider / 'libpineforge.a').write_bytes(b'!<arch>\nexcluded library\n')
            (provider / 'source.tar').write_bytes(b'excluded source archive\n')
            output = root / 'diagnostics'
            self.collect(root / 'build', output)
            for name, content in files.items():
                self.assertEqual((output / ('native-abi-v15-frozen-' + name)).read_text(), content)
            missing = json.loads((output / 'missing.json').read_text())
            self.assertFalse(any(name.startswith('native-abi-v15-frozen/') for name in missing))
            retained = [path.name for path in output.rglob('*') if path.is_file()]
            self.assertNotIn('libpineforge.a', retained)
            self.assertNotIn('source.tar', retained)

    def test_native_abi_control_receipt_is_retained_or_recorded_missing(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            build = root / 'build'
            build.mkdir()
            output = root / 'missing-diagnostics'
            self.collect(build, output)
            self.assertIn('native-abi-receipt.json', json.loads((output / 'missing.json').read_text()))
            receipt = {'status': 'passed', 'executedBinaries': 0,
                       'control': 'v14_current_execution_shape_agnostic_compile'}
            (build / 'native-abi-receipt.json').write_text(json.dumps(receipt))
            output = root / 'complete-diagnostics'
            self.collect(build, output)
            self.assertEqual(json.loads((output / 'native-abi-receipt.json').read_text()), receipt)
            self.assertNotIn('native-abi-receipt.json',
                             json.loads((output / 'missing.json').read_text()))


class CTestDeadlines(unittest.TestCase):
    def test_no_stage_deadline_never_refuses_a_row_however_slow(self):
        # Dispatch has no stage deadline or row-vs-stage inventory restriction.
        for flags in ([], ['--exclude-label', 'slow']):
            with self.subTest(flags=flags):
                runner = mock.Mock(return_value=Completed(0, b'row finished\n'))
                cfg = ci_verify.build_config(['native', *flags], runner=runner,
                                             stream_output=False)
                with tempfile.TemporaryDirectory() as temporary:
                    cfg.build_dir = Path(temporary)
                    driver = ci_verify.Driver(cfg)
                    argv = ci_verify.ctest_command(cfg, cfg.build_dir, jobs=1, junit=False)
                    result = driver.invoke('ctest', argv)
                self.assertEqual(result.returncode, 0)
                runner.assert_called_once_with(argv, extra_env=None,
                                               combine_stderr=True, stream_output=False)
                self.assertEqual([stage['name'] for stage in driver.stages], ['ctest'])

    def test_subprocess_dispatch_has_no_deadline_and_keeps_exit_status(self):
        for code in (0, 8, -9):
            with self.subTest(code=code), mock.patch('ci_verify.subprocess.run') as run:
                run.return_value = subprocess.CompletedProcess(['ctest'], code,
                                                              b'row output', b'diagnostic')
                result = ci_verify.call_runner(default_runner, ['ctest'],
                                              combine_stderr=False, stream_output=False)
                run.assert_called_once()
                self.assertNotIn('timeout', run.call_args.kwargs)
                self.assertEqual(result, Completed(code, b'row output', b'diagnostic'))

    def test_commands_apply_only_debug_build_default_or_explicit_label_exclusion(self):
        for profile in ('release', 'debug', 'kernel', 'sanitizers',
                        'native', 'live-sanitizers', 'live-tsan'):
            cfg = ci_verify.build_config([profile])
            argv = ci_verify.ctest_command(cfg, cfg.build_dir, jobs=16, junit=True)
            self.assertNotIn('-R', argv)
            self.assertNotIn('-E', argv)
            if profile in ('debug', 'sanitizers'):
                self.assertEqual(argv[argv.index('-LE') + 1], 'slow')
            else:
                self.assertNotIn('-LE', argv)
            self.assertIn('--no-tests=error', argv)
            self.assertEqual(argv[argv.index('--timeout') + 1], '0')
        cfg = ci_verify.build_config(['native', '--exclude-label', 'slow'])
        argv = ci_verify.ctest_command(cfg, cfg.build_dir, jobs=16, junit=False)
        self.assertEqual(argv[argv.index('-LE') + 1], 'slow')
        self.assertEqual(argv[argv.index('--timeout') + 1], '0')

    def test_profiles_have_no_deadline_config_or_summary_fields(self):
        for profile in ('release', 'debug', 'kernel', 'native', 'sanitizers',
                        'live-sanitizers', 'live-tsan'):
            with self.subTest(profile=profile):
                cfg = ci_verify.build_config([profile])
                self.assertFalse(hasattr(cfg, 'test_timeout'))
                self.assertFalse(hasattr(cfg, 'ctest_stage_timeout'))
                summary = ci_verify.Driver(cfg).summary
                self.assertNotIn('testTimeoutSeconds', summary)
                self.assertNotIn('ctestTimeoutSeconds', summary)
                argv = ci_verify.ctest_command(cfg, cfg.build_dir, jobs=1, junit=False)
                self.assertEqual(argv[argv.index('--timeout') + 1], '0')
        # An exclusion label does not introduce a deadline.
        cfg = ci_verify.build_config(['sanitizers', '--exclude-label', 'slow'])
        argv = ci_verify.ctest_command(cfg, cfg.build_dir, jobs=1, junit=False)
        self.assertEqual(argv[argv.index('--timeout') + 1], '0')

    def test_removed_deadline_options_are_unrecognised(self):
        for flags in (['--test-timeout', '0'], ['--test-timeout', '-1'],
                      ['--ctest-timeout', '0'], ['--ctest-timeout', '-1'],
                      ['--test-timeout', '1800'], ['--ctest-timeout', '2400'],
                      ['--test-timeout', '900', '--ctest-timeout', '900'],
                      ['--test-timeout', '2401', '--ctest-timeout', '2400']):
            with self.subTest(flags=flags), self.assertRaisesRegex(ConfigError, 'unrecognized arguments'):
                ci_verify.build_config(['native', *flags])

    def test_real_ctest_names_the_hang_and_runs_the_remaining_row(self):
        # A deliberate fixture TIMEOUT must still fail with exit 8, name its
        # row, run the witness and retain supported JUnit. No verifier deadline.
        with tempfile.TemporaryDirectory() as temporary:
            build = Path(temporary)
            (build / 'CTestTestfile.cmake').write_text(
                f'add_test(hanging "{shutil.which("cmake")}" -E sleep 20)\n'
                'set_tests_properties(hanging PROPERTIES TIMEOUT 1)\n'
                f'add_test(witness "{shutil.which("cmake")}" -E echo executed)\n')
            cfg = ci_verify.build_config(['native', '--build-dir', str(build),
                                          '--min-tests', '2'])
            driver = ci_verify.Driver(cfg)
            junit = ci_verify.ctest_supports_junit(ci_verify.default_runner)
            argv = ci_verify.ctest_command(cfg, build, jobs=1, junit=junit)
            result = driver.invoke('ctest', argv, stream_output=False)
            driver.enforce_test_floor(result, registered=2, selected=2)
            self.assertEqual(result.returncode, 8, result.stdout)
            self.assertIn(b'hanging', result.stdout)
            self.assertIn(b'Timeout', result.stdout)
            self.assertIn(b'witness', result.stdout)
            self.assertRegex(result.stdout, rb'witness\s+\.+\s+Passed')
            self.assertEqual(driver.summary['ctestRows'], 2)
            self.assertEqual(driver.summary['ctestSkipped'], [])
            self.assertEqual(driver.stages[0]['status'], 'failed')
            self.assertEqual(driver.stages[0]['exitCode'], 8)
            self.assertIn('ctest', [failure['stage'] for failure in driver.failures])
            if junit:
                self.assertTrue((build / 'ctest-junit.xml').is_file())
                junit_text = (build / 'ctest-junit.xml').read_text()
                self.assertIn('hanging', junit_text)
                self.assertIn('witness', junit_text)
                self.assertIn('<failure', junit_text)
            self.assertIn('Timeout', (build / 'ci-logs/ctest.log').read_text())

    def test_failed_and_skipped_labelled_rows_keep_their_counts(self):
        # Newer CTest prints a listed row's labels after its status, as a main
        # run printed '\t  2 - test_ci_verify (Timeout)    slow' for the timed-out
        # slow row. Those rows must stay counted so a failed run's summary
        # still records how many rows ran, were skipped or could not start.
        self.assertEqual(ctest_rows(
            b'99% tests passed, 1 tests failed out of 941\n\nThe following tests FAILED:\n'
            b'\t  2 - test_ci_verify (Timeout)                          slow\n'
            b'Errors while running CTest\n').ran, 941)
        python = sys.executable
        inventory = '\n'.join((
            f'add_test(labelled_pass "{python}" "-c" "raise SystemExit(0)")',
            f'add_test(labelled_fail "{python}" "-c" "raise SystemExit(3)")',
            f'add_test(labelled_skip "{python}" "-c" "raise SystemExit(77)")',
            'add_test(labelled_not_run "/nonexistent/ci-verify-missing-executable")',
            'set_tests_properties(labelled_pass labelled_fail labelled_skip labelled_not_run '
            'PROPERTIES LABELS "slow;live")',
            'set_tests_properties(labelled_skip PROPERTIES SKIP_RETURN_CODE 77)',
        ))
        with tempfile.TemporaryDirectory() as temporary:
            (Path(temporary) / 'CTestTestfile.cmake').write_text(inventory + '\n')
            discovered = default_runner(
                ['ctest', '--test-dir', temporary, '--show-only=json-v1'],
                stream_output=False)
            self.assertEqual(discovered.returncode, 0, discovered.stdout)
            registered = json.loads(discovered.stdout)['tests']
            self.assertEqual({test['name'] for test in registered},
                             {'labelled_pass', 'labelled_fail', 'labelled_skip',
                              'labelled_not_run'})
            for test in registered:
                with self.subTest(name=test['name']):
                    properties = {item['name']: item['value']
                                  for item in test['properties']}
                    self.assertEqual(set(properties['LABELS']), {'slow', 'live'})
            result = default_runner(
                ['ctest', '--test-dir', temporary, '--output-on-failure', '--no-tests=error',
                 '--parallel', '2'], stream_output=False)
        output = result.stdout.decode('utf-8', 'replace')
        self.assertEqual(result.returncode, 8, output)
        self.assertRegex(output,
                         r'(?m)^[ \t]*2 - labelled_fail \(Failed\)(?:[ \t]+\S.*)?[ \t]*$',
                         output)
        rows = ctest_rows(result.stdout)
        self.assertEqual((rows.total, rows.ran), (4, 2), output)
        self.assertEqual(rows.skipped, ('labelled_skip',), output)
        self.assertEqual(rows.not_run, ('labelled_not_run',), output)


class NativeLiveEquivalenceCTest(unittest.TestCase):
    """Source wiring and compiler-free adapter controls.

    The tiny driver below is a fixture, never the corpus e2e or a compiler.
    The supervisor separately proves the registered row with the real driver.
    """

    def test_registered_row_has_build_tree_outputs_and_status_only_skip(self):
        cmake = (ROOT / 'runner' / 'CMakeLists.txt').read_text()
        row_name = r'native_live_equivalence_e2e_\$\{_pf_equivalence_probe\}'
        row = re.search(r'add_test\(NAME ' + row_name + r'\s+(.*?)\)',
                        cmake, re.S)
        self.assertIsNotNone(row, 'each equivalence probe needs a permanent runner CTest row')
        command = row.group(1)
        self.assertIn('${Python3_EXECUTABLE} -B', command)
        self.assertIn('${PROJECT_SOURCE_DIR}/tests/native_live_equivalence_ctest.py', command)
        self.assertIn('--script ${PROJECT_SOURCE_DIR}/tests/native_live_equivalence_e2e.py', command)
        self.assertIn('--probes ${_pf_equivalence_probe}', command)
        self.assertIn('--build-dir ${PROJECT_BINARY_DIR}', command)
        self.assertIn('${_pf_genuine_retry_sanitizer_args}', command)
        for option in ('--libraries-dir', '--out'):
            self.assertRegex(command, re.escape(option) + r'\s+\$\{CMAKE_CURRENT_BINARY_DIR\}/')
        self.assertIn('/${_pf_equivalence_probe}/libraries', command)
        self.assertIn('/${_pf_equivalence_probe}/output', command)
        properties = re.search(
            r'set_tests_properties\(' + row_name + r'\s+PROPERTIES\s+(.*?)\)',
            cmake, re.S)
        self.assertIsNotNone(properties)
        self.assertRegex(properties.group(1), r'\bSKIP_RETURN_CODE\s+77\b')
        self.assertRegex(properties.group(1), r'\bLABELS\s+private_fixtures\b')
        self.assertNotRegex(properties.group(1),
                            r'\b(SKIP_REGULAR_EXPRESSION|PASS_REGULAR_EXPRESSION|WILL_FAIL|DISABLED)\b')
        probes = driver_probes((ROOT / 'tests' / 'native_live_equivalence_e2e.py').read_text())
        pinned = ci_verify.private_fixture_rows(ROOT)
        self.assertNotIn('native_live_equivalence_e2e', pinned)
        for probe in probes:
            self.assertIn('native_live_equivalence_e2e_' + probe, pinned)
        # The same runtime preload/finalization contract must reach both
        # ctypes witnesses in ASan and TSan builds.
        self.assertRegex(cmake, r'set_tests_properties\(native_live_genuine_retry_e2e\s+'
                         r'\$\{_pf_equivalence_rows\}\s+PROPERTIES ENVIRONMENT')
        self.assertIn('list(APPEND _pf_equivalence_rows '
                      'native_live_equivalence_e2e_${_pf_equivalence_probe})', cmake)
        cover = re.search(r'add_test\(NAME test_native_live_equivalence_split\s+(.*?)\)',
                          cmake, re.S)
        self.assertIsNotNone(cover)
        self.assertEqual(cover.group(1).split(), [
            'COMMAND', '${Python3_EXECUTABLE}', '-B',
            '${PROJECT_SOURCE_DIR}/scripts/test_native_live_equivalence_split.py'])
        self.assertNotIn('test_native_live_equivalence_split', pinned)

    def test_each_probe_inherits_the_private_fixture_pin(self):
        probes = driver_probes((ROOT / 'tests' / 'native_live_equivalence_e2e.py').read_text())
        pinned = ci_verify.private_fixture_rows(ROOT)
        self.assertNotIn('native_live_equivalence_e2e', pinned)
        # The pinned rows, with the fifteen *_private rows that read their fixture at run time.
        # expectation corrected: 382 -> 379, because three rows that read no private fixture run in public.
        self.assertEqual(len(pinned), 379 - 1 + len(probes))
        for probe in probes:
            self.assertIn('native_live_equivalence_e2e_' + probe, pinned)

    def test_inventory_decision_and_prerequisites_are_documented(self):
        source = (ROOT / 'scripts' / 'ci_verify.py').read_text()
        function = source.split('def runner_e2e_test_names(', 1)[1].split('\n\n', 1)[0]
        self.assertIn('native-live.yml', function)
        self.assertIn('corpus', function)
        self.assertIn('docs/ci.md', function)
        docs = (ROOT / 'docs' / 'ci.md').read_text()
        self.assertIn('`native_live_equivalence_e2e_<probe>`', docs)
        self.assertIn('runner_e2e_test_names()', docs)
        self.assertNotIn('corpus equivalence driver is not a runner CTest row', docs)

    def test_mandatory_row_raises_live_run_floor_in_both_fixture_worlds(self):
        # 13 - 1 + 8 probe rows + 1 cover row = 21 required run rows.
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary)
            for transport_present in (False, True):
                if transport_present:
                    (source / 'runner').mkdir()
                    (source / 'runner' / 'transport.cpp').write_text('// fixture\n')
                for overlay in ('', '1'):
                    with self.subTest(transport=transport_present, overlay=overlay), \
                            mock.patch.dict(os.environ, {'PINEFORGE_PRIVATE_FIXTURES': overlay}):
                        for profile in ci_verify.LIVE_ONLY_PROFILES:
                            self.assertEqual(ci_verify.profile_min_tests(ci_verify.PROFILE[profile], source),
                                             21 if transport_present else 20)

    def test_live_feed_materialization_follows_profile_and_is_lfs_explicit(self):
        # Exercise the prerequisite method alone: no guards, configure or
        # compiler is invoked by this control.
        for profile in ci_verify.PROFILES:
            with self.subTest(profile=profile), tempfile.TemporaryDirectory() as temporary:
                config = validate_config(parse_args(
                    [profile, '--build-dir', temporary], source=ROOT), source=ROOT)
                driver = ci_verify.Driver(config)
                calls = []

                def invoke(stage, argv):
                    calls.append((stage, argv))
                    return Completed(0, b' 0123456789abcdef corpus\n', b'')

                with mock.patch.object(driver, 'invoke', side_effect=invoke):
                    self.assertTrue(driver.ensure_corpus_submodule())
                lfs = [argv for stage, argv in calls if stage == 'corpus-live-feed']
                expected = config.profile.live_runner and config.profile.source_layer
                self.assertEqual(bool(lfs), expected)
                if expected:
                    self.assertEqual(lfs, [[
                        'git', '-C', str(ROOT / 'corpus'), 'lfs', 'pull',
                        '--include=data/ohlcv_ETH-USDT-USDT_1m.csv', '--exclude=']])
        workflow = (ROOT / '.github' / 'workflows' / 'native-live.yml').read_text()
        install = next(line for line in workflow.splitlines() if 'apt-get install' in line)
        self.assertIn('git-lfs', install.split())

    def fixture(self, temporary, *, missing=None, exit_code=0, exception=False):
        root = Path(temporary) / 'source'
        build = Path(temporary) / 'build'
        script = root / 'tests' / 'native_live_equivalence_e2e.py'
        script.parent.mkdir(parents=True)
        script.write_text(
            "PROBES = {'probe-alpha': {'market'}, 'probe-beta': {'limit'}}\n"
            "import argparse, json\nfrom pathlib import Path\n"
            "parser = argparse.ArgumentParser()\n"
            "for option in ('--root', '--build-dir', '--libraries-dir', '--out'):\n"
            "    parser.add_argument(option, required=True)\n"
            "parser.add_argument('--probes', nargs='+', choices=list(PROBES))\n"
            "args = parser.parse_args()\n"
            "Path(args.out).mkdir(parents=True, exist_ok=False)\n"
            "Path(args.libraries_dir).mkdir(parents=True, exist_ok=False)\n"
            "print('DRIVER_EXECUTED ' + json.dumps(vars(args)), flush=True)\n"
            + ("raise RuntimeError('driver fixture failure')\n" if exception
               else f"raise SystemExit({exit_code})\n"))
        paths = [
            build / 'bin' / 'pineforge-live', build / 'compile_commands.json',
            build / 'lib' / 'libpineforge.a',
            root / 'corpus' / 'data' / 'ohlcv_ETH-USDT-USDT_1m.csv',
            root / 'tests' / 'native_live_receipts.py',
            *(root / 'corpus' / 'validation' / probe / 'generated.cpp'
              for probe in ('probe-alpha', 'probe-beta')),
        ]
        for path in paths:
            if missing is None or not path.as_posix().endswith(missing):
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text('// prerequisite fixture only\n')
        command = [sys.executable, '-B', str(ROOT / 'tests' / 'native_live_equivalence_ctest.py'),
                   '--script', str(script), '--root', str(root), '--build-dir', str(build),
                   '--libraries-dir', str(build / 'libraries'), '--out', str(build / 'results')]
        return command

    def invoke_fixture(self, command):
        return subprocess.run(command, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              env={key: value for key, value in os.environ.items()
                                   if key not in ('LD_PRELOAD', 'DYLD_INSERT_LIBRARIES')})

    def test_each_missing_prerequisite_skips_once_without_executing_driver(self):
        for missing in ('bin/pineforge-live', 'compile_commands.json', 'lib/libpineforge.a',
                        'corpus/data/ohlcv_ETH-USDT-USDT_1m.csv', 'tests/native_live_receipts.py',
                        'corpus/validation/probe-alpha/generated.cpp',
                        'corpus/validation/probe-beta/generated.cpp'):
            with self.subTest(missing=missing), tempfile.TemporaryDirectory() as temporary:
                result = self.invoke_fixture(self.fixture(temporary, missing=missing))
                self.assertEqual(result.returncode, 77, result.stdout + result.stderr)
                self.assertEqual(len(result.stdout.splitlines()), 1)
                self.assertTrue(result.stdout.startswith(
                    'SKIP native_live_equivalence_e2e prerequisites absent: '), result.stdout)
                self.assertIn(missing, result.stdout)
                self.assertNotIn('DRIVER_EXECUTED', result.stdout)

    def test_ready_driver_executes_and_runtime_failures_never_become_skips(self):
        for exit_code in (0, 1, 2, 77, 256, -256):
            with self.subTest(exit_code=exit_code), tempfile.TemporaryDirectory() as temporary:
                result = self.invoke_fixture(self.fixture(temporary, exit_code=exit_code))
                self.assertIn('DRIVER_EXECUTED ', result.stdout, result.stdout + result.stderr)
                self.assertEqual(result.returncode, 0 if exit_code == 0 else 1,
                                 result.stdout + result.stderr)
                self.assertNotIn('SKIP ', result.stdout)
        with tempfile.TemporaryDirectory() as temporary:
            result = self.invoke_fixture(self.fixture(temporary, exception=True))
            self.assertNotEqual(result.returncode, 0)
            self.assertNotEqual(result.returncode, 77)
            self.assertIn('driver fixture failure', result.stderr)

    def test_selected_probes_are_forwarded_verbatim_and_keep_failure_status(self):
        for probes in (['probe-alpha'], ['probe-beta'], ['probe-beta', 'probe-alpha']):
            for exit_code, exception in ((0, False), (77, False), (256, False), (0, True)):
                with self.subTest(probes=probes, exit_code=exit_code, exception=exception), \
                        tempfile.TemporaryDirectory() as temporary:
                    command = self.fixture(temporary, exit_code=exit_code, exception=exception)
                    result = self.invoke_fixture([*command, '--probes', *probes])
                    receipt = next((line.removeprefix('DRIVER_EXECUTED ')
                                    for line in result.stdout.splitlines()
                                    if line.startswith('DRIVER_EXECUTED ')), None)
                    self.assertIsNotNone(receipt, result.stdout + result.stderr)
                    self.assertEqual(json.loads(receipt)['probes'], probes)
                    self.assertEqual(result.returncode, 1 if exception or exit_code else 0,
                                     result.stdout + result.stderr)
                    self.assertNotIn('SKIP ', result.stdout)
                    if exception:
                        self.assertIn('driver fixture failure', result.stderr)

    def test_reruns_retain_distinct_outputs_and_libraries_under_build_tree(self):
        with tempfile.TemporaryDirectory() as temporary:
            command = self.fixture(temporary)
            receipts = []
            for _ in range(2):
                result = self.invoke_fixture(command)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                receipt = json.loads(next(line.removeprefix('DRIVER_EXECUTED ')
                                         for line in result.stdout.splitlines()
                                         if line.startswith('DRIVER_EXECUTED ')))
                for option in ('out', 'libraries_dir'):
                    self.assertTrue(Path(receipt[option]).is_relative_to(
                        (Path(temporary) / 'build').resolve()))
                    self.assertTrue(Path(receipt[option]).is_dir())
                receipts.append(receipt)
            for option in ('out', 'libraries_dir'):
                self.assertNotEqual(receipts[0][option], receipts[1][option])
                self.assertTrue(Path(receipts[0][option]).is_dir())


def collected_ci_verify_tests():
    """Collect real unittest cases without running bodies or module fixtures."""
    def cases(suite):
        for item in suite:
            if isinstance(item, unittest.TestSuite):
                yield from cases(item)
            else:
                yield item

    loader = unittest.TestLoader()
    suite = loader.loadTestsFromModule(sys.modules[__name__])
    if loader.errors:
        raise RuntimeError('\n'.join(loader.errors))
    tests = sorted(cases(suite), key=lambda case: case.id())
    names = [case.id() for case in tests]
    if not names or len(names) != len(set(names)):
        raise ValueError('ci_verify collection must be nonempty with unique test ids')
    return tests


def ci_verify_test_main():
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument('--slice', metavar='INDEX/COUNT')
    parser.add_argument('--collect-only', action='store_true')
    options, remaining = parser.parse_known_args()
    if options.slice is None and not options.collect_only:
        # Preserve the existing unittest CLI for direct, unsliced invocations.
        unittest.main(argv=[sys.argv[0], *remaining])
    if remaining:
        parser.error('slice execution and collection do not accept extra unittest selectors')
    tests = collected_ci_verify_tests()
    if options.slice is not None:
        match = re.fullmatch(r'([1-9][0-9]*)/([1-9][0-9]*)', options.slice)
        if match is None:
            parser.error('--slice must be INDEX/COUNT with 1 <= INDEX <= COUNT')
        index, count = map(int, match.groups())
        if index > count:
            parser.error('--slice must satisfy 1 <= INDEX <= COUNT')
        if count > len(tests):
            parser.error('--slice would create an empty slice')
        # One-based row I owns sorted zero-based test indices I-1, I-1+K, ...
        tests = tests[index - 1::count]
    if not tests:
        parser.error('--slice selected an empty slice')
    if options.collect_only:
        print(json.dumps([case.id().removeprefix(__name__ + '.') for case in tests]))
        return 0
    result = unittest.TextTestRunner().run(unittest.TestSuite(tests))
    return int(not result.wasSuccessful())


class SharedCcache(unittest.TestCase):
    @staticmethod
    def _which(tool):
        return '/usr/bin/ccache' if tool == 'ccache' else f'/usr/bin/{tool}'

    def _config(self, profile='release', *, shared=False, local=False,
                build_dir='tmp-build'):
        argv = [profile, '--build-dir', str(build_dir)]
        if shared:
            argv.append('--shared-ccache')
        if local:
            argv.append('--ccache')
        args = ci_verify.parse_args(argv, source=ci_verify.ROOT)
        return ci_verify.validate_config(
            args, source=ci_verify.ROOT, which=self._which)

    def test_shared_ccache_on_cmake_and_step_environment(self):
        with mock.patch.dict(
                os.environ, {'PINEFORGE_PRIVATE_FIXTURES': ''}, clear=False):
            for name in ci_verify.PROFILES:
                with self.subTest(profile=name), tempfile.TemporaryDirectory() as temporary:
                    cfg = self._config(name, shared=True, build_dir=temporary)
                    seen = []

                    def runner(argv, **kwargs):
                        seen.append(kwargs.get('extra_env'))
                        return Completed(0)

                    cfg.runner = runner
                    values = ci_verify.cmake_cache_definitions(cfg)
                    ci_verify.Driver(cfg).invoke('compile-check', ['compile'])
                    self.assertEqual(
                        values['CMAKE_C_COMPILER_LAUNCHER'], cfg.ccache_path)
                    self.assertEqual(
                        values['CMAKE_CXX_COMPILER_LAUNCHER'], cfg.ccache_path)
                    self.assertEqual(seen, [{
                        'CCACHE_COMPILERCHECK': 'content',
                        'CCACHE_NAMESPACE': cfg.profile.name,
                        'CCACHE_REMOTE_ONLY': 'false',
                    }])

    def test_shared_ccache_environment_form_enables_flag(self):
        with mock.patch.dict(
                os.environ, {'PINEFORGE_VERIFY_SHARED_CCACHE': '1',
                             'PINEFORGE_PRIVATE_FIXTURES': ''}, clear=False):
            cfg = self._config()
            self.assertTrue(cfg.shared_ccache)
            self.assertEqual(
                ci_verify.ccache_environment(cfg)['CCACHE_NAMESPACE'],
                cfg.profile.name)

    def test_shared_ccache_on_namespaces_all_profiles(self):
        with mock.patch.dict(
                os.environ, {'PINEFORGE_PRIVATE_FIXTURES': ''}, clear=False):
            configs = [self._config(name, shared=True) for name in ci_verify.PROFILES]
            namespaces = {
                ci_verify.ccache_environment(cfg)['CCACHE_NAMESPACE']
                for cfg in configs
            }
        self.assertEqual(namespaces, set(ci_verify.PROFILES))

    def test_shared_ccache_private_namespace_is_separate(self):
        with mock.patch.dict(
                os.environ, {'PINEFORGE_PRIVATE_FIXTURES': 'enabled'}, clear=False):
            cfg = self._config(shared=True)
            self.assertEqual(
                ci_verify.ccache_environment(cfg)['CCACHE_NAMESPACE'],
                'release-private')

    def test_shared_ccache_on_preserves_ctest_selection(self):
        with mock.patch.dict(
                os.environ, {'PINEFORGE_VERIFY_SHARED_CCACHE': ''}, clear=False):
            for name in ci_verify.PROFILES:
                with self.subTest(profile=name):
                    off = self._config(name)
                    on = self._config(name, shared=True)
                    test_dir = ci_verify.ROOT / 'build'
                    self.assertEqual(
                        ci_verify.ctest_command(off, test_dir, jobs=4, junit=False),
                        ci_verify.ctest_command(on, test_dir, jobs=4, junit=False))

    def test_shared_ccache_off_preserves_cmake_and_environment(self):
        with mock.patch.dict(
                os.environ, {'PINEFORGE_VERIFY_SHARED_CCACHE': ''}, clear=False):
            for name in ci_verify.PROFILES:
                with self.subTest(profile=name), tempfile.TemporaryDirectory() as temporary:
                    cfg = self._config(name, build_dir=temporary)
                    seen = []

                    def runner(argv, **kwargs):
                        seen.append(kwargs.get('extra_env'))
                        return Completed(0)

                    cfg.runner = runner
                    values = ci_verify.cmake_cache_definitions(cfg)
                    ci_verify.Driver(cfg).invoke('compile-check', ['compile'])
                    self.assertNotIn('CMAKE_C_COMPILER_LAUNCHER', values)
                    self.assertNotIn('CMAKE_CXX_COMPILER_LAUNCHER', values)
                    self.assertEqual(seen, [None])

    def test_shared_ccache_local_option_still_binds_and_requires_tool(self):
        with mock.patch.dict(
                os.environ, {'PINEFORGE_VERIFY_SHARED_CCACHE': ''}, clear=False):
            with tempfile.TemporaryDirectory() as temporary:
                cfg = self._config(local=True, build_dir=temporary)
                values = ci_verify.cmake_cache_definitions(cfg)
                seen = []

                def runner(argv, **kwargs):
                    seen.append(kwargs.get('extra_env'))
                    return Completed(0)

                cfg.runner = runner
                ci_verify.Driver(cfg).invoke('compile-check', ['compile'])
        self.assertEqual(values['CMAKE_C_COMPILER_LAUNCHER'], cfg.ccache_path)
        self.assertEqual(values['CMAKE_CXX_COMPILER_LAUNCHER'], cfg.ccache_path)
        self.assertEqual(seen, [{'CCACHE_COMPILERCHECK': 'content'}])

        def no_ccache(tool):
            return None if tool == 'ccache' else f'/usr/bin/{tool}'

        with mock.patch.dict(
                os.environ, {'PINEFORGE_VERIFY_SHARED_CCACHE': ''}, clear=False):
            args = ci_verify.parse_args(['release', '--ccache'])
            with self.assertRaisesRegex(
                    ci_verify.ConfigError, 'optional --ccache requires'):
                ci_verify.validate_config(
                    args, source=ci_verify.ROOT, which=no_ccache)


if __name__ == '__main__':
    raise SystemExit(ci_verify_test_main())
