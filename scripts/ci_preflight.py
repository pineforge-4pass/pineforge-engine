#!/usr/bin/env python3
"""Fast CI wiring and source checks. Does not build or verify the engine.

Run this before the complete ci_verify.py profiles. Both local use and GitHub
Actions require actionlint 1.7.12; missing tools and failed checks fail closed.

The documentation guards ``doc-anchors`` and ``doc-lint`` are
ordinary fail-closed stages. They ran ADVISORY for exactly as long as their
offenders existed - the stale ``file:line`` anchors and the stale prose the two
page-rewriting lanes L14-B and L14-C were written to remove - and the
``--strict-docs`` flag that promoted them is gone with that state: the pages
are clean, so a guard that can be asked not to bind is decoration. The advisory
*mechanism* stays (a stage may still be declared ``(name, argv, True)``), for
the next guard that lands before the drift it names is gone.

``design-inventory`` and ``doc-pine-coverage`` were fail-closed from the day
they landed: each holds a convention its document already follows on every row,
so neither had drift to report or anything to wait for.
"""
from __future__ import annotations

import argparse
from collections.abc import Iterator
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import threading
import time
import unicodedata

from check_abi_pin_guard import NotCompared
from check_test_registration import _expand_args, parse_cmake_commands
from ci_verify import (ROOT, PINNED_SLOW_TEST_ROWS, PRIVATE_FIXTURE_SKIP_LITERAL,
                       private_fixtures_overlay, source_guard_commands)
from ci_verifier_classes import verifier_class_tier
from ci_run_unittest_shards import default_shard_count
from git_main_base import MAIN_TIP_NOTICE

ACTIONLINT_VERSION = '1.7.12'
# File-only policy needs an identity even in an exported tree with no git remote.
# --repository overrides this canonical repository; the mirror test pins both.
RUNNER_ALLOWLIST_REPOSITORY = 'pineforge-4pass/pineforge-engine'
RUNNER_ALLOWLIST_FILE = '.github/runner-group-allowlist.txt'
PROTECTED_RUNNER_ALLOWLIST_FILE = '.github/runner-group-15-allowlist.txt'
# Pin the exact ordered names extracted from the CMake slow-label list.
# Both CI suites include their covers.
PR_SLOW_ROWS = (
    'test_adapter_live_state_equivalence',
    'test_adapter_live_state_scaling',
    'test_adapter_reissue_binding',
    'test_adapter_spec_shadowing_mutations',
    'test_aggregate_cpp_versions',
    'test_broker_state_hash_coverage_mutations',
    'test_chart_day_memo',
    *(f'test_ci_preflight_slice_{index}' for index in range(1, 9)),
    'test_ci_preflight_slices_cover',
    'test_ci_verify_fetch_lock',
    *sorted(f'test_ci_verify_slice_{index}' for index in range(1, 49)),
    'test_ci_verify_slices_cover',
    'test_cmake_version_source',
    'test_compile_inventory_pipeline',
    'test_docs_doxygen_retry',
    'test_kernel_profile_rows_controls',
    'test_l10recon1_merge_fill_liveness',
    'test_local_time_fields',
    'test_magnifier_endpoints4',
    'test_native_bar_open_hook',
    'test_native_cpp_abi',
    'test_native_cpp_versions',
    'test_native_definition_index',
    'test_native_event_retention',
    'test_native_group_absorption',
    'test_native_group_keep_handle',
    'test_native_handle_stable_replace',
    'test_native_host_reads',
    'test_native_include_independence_tooling',
    'test_native_lookup_memos',
    'test_native_match_band_precheck',
    'test_native_match_row_reuse',
    'test_native_precommit_hook',
    'test_native_quiet_point',
    'test_native_runtime_ambient',
    'test_native_script_bucket_completions',
    'test_native_settlement_carry',
    *(f'test_selected_window_ownership_manifest_controls_shard_{index}of4'
      for index in range(1, 5)),
)
PR_FAST_ROWS_SHA256 = '2cb4ca445fbf30f813a8bc036e5a88e7b157be40496d9502445581dcd81ea4f7'
# Every migrated job runs on a standard hosted Ubuntu image: x86 on
# ubuntu-24.04 and arm64 on ubuntu-24.04-arm. An unpinned job in a migrated
# workflow must use the x86 image. The legacy release form keeps its protected
# GKP labels and its Bookworm old-glibc path; the hosted release form uses the
# standard x86 image and the reviewed released-archive comparison.
HOSTED_X86_RUNNER = 'ubuntu-24.04'
HOSTED_ARM_RUNNER = 'ubuntu-24.04-arm'
# Only these jobs run on macOS: the pull request job of macos.yml, which builds
# the library there; the play, mac-archive and guide jobs of macos-parity.yml,
# which run the strategies of the corpus (there and on Linux), build the Mac
# archive and follow the Mac guide with it; and the release's Mac archive build.
# None has a credential but play, whose checkout step takes the corpus's read key.
HOSTED_MAC_RUNNER = 'macos-26'
MAC_PARITY_WORKFLOW = 'macos-parity.yml'
PR_RUNNER = HOSTED_X86_RUNNER
POST_RUNNER = HOSTED_X86_RUNNER
# The probe, promotion and both release forms keep their release-only events
# and environments.
PROTECTED_RUNNER = HOSTED_X86_RUNNER
RELEASE_RUNNER = 'gkp-od-4cpu-8gb-amd64'
PREBUILT_RUNNER = 'gkp-od-16cpu-32gb-amd64-128gb'
PREBUILT_ARM_RUNNER = 'ubuntu-22.04-arm'
# The same system for the live programs on x86_64.
PREBUILT_LIVE_RUNNER = 'ubuntu-22.04'
# Only release.yml may name GKP labels. The legacy form retains both protected
# release labels; the hosted form has only the protected prebuilt cell.
GKP_JOB_RUNNERS = {
    'release.yml': {'release': RELEASE_RUNNER, 'notify-hub': RELEASE_RUNNER,
                    'prebuilt': PREBUILT_RUNNER},
}
GKP_JOB_ENVIRONMENTS = {
    'release.yml': {'release': 'release', 'notify-hub': 'release'},
    'release-ruleset-probe.yml': {'probe': 'release'},
    'promote-baseline.yml': {'promote': 'release-bot'},
}
GKE_MATRIX_RUNNER = '${{ matrix.runner }}'
NATIVE_X86_JOB = 'build-x86-gcc133'
NATIVE_X86_HELPER = 'scripts/ci_native_x86_release.py'
# Historical table names: the *_JOB_LABELS / *_JOB_RUNNERS tables below now pin
# the standard hosted images, one exact label per job (the native profile job
# keeps its two-row matrix, both rows on the x86 image).
GKE_JOB_LABELS = {
    'gke-pr.yml': {'preflight': HOSTED_X86_RUNNER, 'build': HOSTED_X86_RUNNER,
                   NATIVE_X86_JOB: HOSTED_X86_RUNNER,
                   'build-debug': HOSTED_X86_RUNNER,
                   'corpus-parity-subset': HOSTED_X86_RUNNER},
    'ci-post.yml': {'preflight': HOSTED_X86_RUNNER,
                    NATIVE_X86_JOB: HOSTED_X86_RUNNER,
                    'smoke': HOSTED_X86_RUNNER, 'smoke-arm': HOSTED_ARM_RUNNER,
                    'sanitizers': HOSTED_X86_RUNNER},
    'corpus-parity.yml': {'corpus-parity': HOSTED_X86_RUNNER,
                          'corpus-parity-subset': HOSTED_X86_RUNNER},
    'native-live.yml': {'native-live': GKE_MATRIX_RUNNER,
                        'native-live-shards': HOSTED_X86_RUNNER},
}
# The arm admission variant has its own exact inventory; main keeps the old one.
GKE_PR_ARM_JOB_LABELS = {**GKE_JOB_LABELS['gke-pr.yml'], 'build-arm': HOSTED_ARM_RUNNER}
# Add these rows only when the corpus admission variant is selected.
GKE_PR_CORPUS_JOB_LABELS = {'corpus-gitlink-result': HOSTED_X86_RUNNER}
GKE_LIGHT_JOB_RUNNERS = {
    'ci-post.yml': dict.fromkeys(('authz', 'changes', 'build-gate'), HOSTED_X86_RUNNER),
    'native-live.yml': dict.fromkeys(
        ('authz', 'native-live-native', 'native-live-gate'), HOSTED_X86_RUNNER),
    'corpus-parity.yml': {'authz': HOSTED_X86_RUNNER},
    'docs-post.yml': {'authz': HOSTED_X86_RUNNER},
    'release-ruleset-probe.yml': {'authz': HOSTED_X86_RUNNER},
    'promote-baseline.yml': {'promote-guard': HOSTED_X86_RUNNER},
}
# Admitted PR and post jobs use the hosted label or the exact native profile matrix.
GKE_JOB_RUNNERS = {
    name: {**GKE_JOB_LABELS.get(name, {}),
           **GKE_LIGHT_JOB_RUNNERS.get(name, {})}
    for name in {**GKE_JOB_LABELS, **GKE_LIGHT_JOB_RUNNERS}
}
CI_EVENTS = '''on:
  pull_request:
    # Draft transitions stay visible here; the GKE admission workflow refuses
    # draft pull requests and ready_for_review starts a new admission run.
    types: [opened, synchronize, reopened, ready_for_review, converted_to_draft]
'''
CI_CONCURRENCY = '''concurrency:
  group: ${{ github.workflow }}-${{ github.event.pull_request.number || github.run_id }}
  cancel-in-progress: true
'''
POST_CI_EVENTS = '''on:
  push:
    branches: [main]
  schedule:
    - cron: '30 1 * * *'
  workflow_dispatch:
'''
MATRIX_RUNNER = '${{ fromJSON(matrix.platform.runner) }}'
MATRIX_LINUX_RUNNER = f"'{PR_RUNNER}'"
HOSTED_MATRIX_RUNNER = '${{ matrix.runner }}'
MAC_PARITY_STRATEGY = ('    strategy:\n'
                       '      fail-fast: false\n'
                       '      matrix:\n'
                       f'        runner: [{HOSTED_MAC_RUNNER}, {HOSTED_X86_RUNNER}]\n'
                       '        part: [1, 2, 3, 4]\n')
# Strategies preserve existing check names without using events to route a job.
BUILD_STRATEGY = ('    strategy:\n'
                  '      fail-fast: false\n'
                  '      matrix:\n'
                  '        platform:\n'
                  '          - os: ubuntu-24.04\n'
                  '        build_type: [Release]\n')
BUILD_NAME = 'build (${{ matrix.platform.os }}, ${{ matrix.build_type }})'
RELEASE_STRATEGY = ('    strategy:\n'
                    '      fail-fast: false\n'
                    '      matrix:\n'
                    '        include:\n'
                    '          - triple: linux-x86_64\n'
                    f'            runner: {PREBUILT_RUNNER}\n'
                    '          - triple: linux-aarch64\n'
                    f'            runner: {PREBUILT_ARM_RUNNER}\n')
NATIVE_STRATEGY = f'''    strategy:
      fail-fast: false
      matrix:
        include:
          - profile: live-sanitizers
            build_dir: build-live-sanitizers
            runner: {HOSTED_X86_RUNNER}
          - profile: live-tsan
            build_dir: build-live-tsan
            runner: {HOSTED_X86_RUNNER}
'''
NATIVE_SHARD_STRATEGY = '''    strategy:
      fail-fast: false
      matrix:
        shard: [1, 2, 3, 4]
        include:
          - profile: native
            build_dir: build-live
'''
NATIVE_SHARD_PROOF_STEP = '''      - name: Record native shard proof
        id: shard-proof
        shell: python
        env:
          SHARD_INDEX: ${{ matrix.shard }}
        run: |
          import json
          import os
          from pathlib import Path
          source = Path("build-live/ci-summary.json")
          print(f"Reading native shard proof: {source}", flush=True)
          summary = json.loads(source.read_text())
          index = int(os.environ["SHARD_INDEX"])
          if (summary.get("profile") != "native" or summary.get("status") != "passed"
                  or type(summary.get("exitCode")) is not int or summary["exitCode"] != 0
                  or summary.get("failures") != []
                  or summary.get("ctestShard") != {"index": index, "count": 4}):
              raise SystemExit("native shard summary did not pass")
          with Path(os.environ["GITHUB_OUTPUT"]).open("a") as output:
              output.write(f"shard_{index}=success\\n")
'''
NATIVE_SHARD_GATE_STEP = '''      - name: Require every native shard to have passed
        env:
          AUTHZ_RESULT: ${{ needs.authz.result }}
          SHARDS_RESULT: ${{ needs.native-live-shards.result }}
          SHARD_1_RESULT: ${{ needs.native-live-shards.outputs.shard_1 }}
          SHARD_2_RESULT: ${{ needs.native-live-shards.outputs.shard_2 }}
          SHARD_3_RESULT: ${{ needs.native-live-shards.outputs.shard_3 }}
          SHARD_4_RESULT: ${{ needs.native-live-shards.outputs.shard_4 }}
        run: |
          printf 'native shards: %s\\n' "$SHARDS_RESULT"
          if test "$SHARDS_RESULT" = cancelled; then
            printf 'HANG (re-run): a native shard job was cancelled\\n'
          fi
          test "$AUTHZ_RESULT" = success
          test "$SHARDS_RESULT" = success
          test "$SHARD_1_RESULT" = success
          test "$SHARD_2_RESULT" = success
          test "$SHARD_3_RESULT" = success
          test "$SHARD_4_RESULT" = success
'''
NATIVE_GATE_STEP = '''      - name: Require every native profile to have passed
        env:
          AUTHZ_RESULT: ${{ needs.authz.result }}
          PROFILES_RESULT: ${{ needs.native-live.result }}
          NATIVE_RESULT: ${{ needs.native-live-native.result }}
        run: |
          printf 'native profiles: %s\\n' "$PROFILES_RESULT"
          printf 'native shard aggregate: %s\\n' "$NATIVE_RESULT"
          if test "$PROFILES_RESULT" = cancelled || test "$NATIVE_RESULT" = cancelled; then
            printf 'HANG (re-run): a native profile job was cancelled, which is how the platform stops a job at its 360-minute maximum\\n'
          fi
          test "$AUTHZ_RESULT" = success
          test "$PROFILES_RESULT" = success
          test "$NATIVE_RESULT" = success
'''
NATIVE_EXCLUSION = "${{ matrix.profile == 'native' && inputs.exclude_slow && '--exclude-label slow' || '' }}"
# Build and CTest parallelism is the core count of whichever runner took the job.
CORES = '"$(getconf _NPROCESSORS_ONLN)"'
VERIFY, PARITY = 'ci_verify.py', 'check_corpus_parity.sh'
NATIVE_X86_COMMAND = 'ci_native_x86_release.py'
NATIVE_X86_BUILD_DIR = 'build-x86-gcc133'
NATIVE_X86_ARTIFACT_DIR = 'ci-native-x86-gcc133'
NATIVE_X86_UPLOAD = 'actions/upload-artifact@ea165f8d65b6e75b540449e92b4886f43607fa02'
NATIVE_X86_RUN = (
    f'| python3 {NATIVE_X86_HELPER} --source . '
    f'--build-dir {NATIVE_X86_BUILD_DIR} --artifact-dir {NATIVE_X86_ARTIFACT_DIR} '
    f'--jobs {CORES}')
NATIVE_X86_BUILD_STEP = '      - name: Build native x86 GNU 13.3.0 Release'
NATIVE_X86_ARTIFACT_STEP = '      - name: Retain native x86 GNU 13.3.0 build artifacts'
PARITY_COMMAND = f'JOBS={CORES} ./scripts/{PARITY}'
# Every inline job in the workflows a CI run starts, and the command that
# must carry the core count. Fleet choice comes only from the event graph.
# No job or step may declare timeout-minutes: owner #827 removed every
# declaration on 2026-10-20.
# GitHub's own 6 h platform maximum is the only bound; docs/ci.md says so.
JOB_COMMANDS = {
    'ci.yml': {'authz': None},
    'gke-pr.yml': {'admit': None, 'preflight': None, 'build': None,
                   NATIVE_X86_JOB: NATIVE_X86_COMMAND,
                   'build-debug': None, 'corpus-parity-subset': PARITY,
                   'legs': None, 'result': None},
    'ci-post.yml': {'authz': None, 'changes': None, 'preflight': None,
                    NATIVE_X86_JOB: NATIVE_X86_COMMAND,
                    'smoke': None, 'smoke-arm': None, 'sanitizers': None,
                    'build-gate': None},
    'native-live.yml': {'authz': None, 'native-live': VERIFY, 'native-live-shards': VERIFY,
                        'native-live-native': None, 'native-live-gate': None},
    'corpus-parity.yml': {'authz': None, 'corpus-parity': PARITY, 'corpus-parity-subset': PARITY},
    'docs.yml': {'authz': None, 'build': None},
    'docs-post.yml': {'authz': None, 'build': None},
    MAC_PARITY_WORKFLOW: {'play': None, 'compare': None, 'mac-archive': None, 'guide': None},
}
GKE_PR_ARM_JOB_COMMANDS = {**JOB_COMMANDS['gke-pr.yml'], 'build-arm': None}
GKE_PR_CORPUS_JOB_COMMANDS = {'corpus-gitlink-result': None}
# Exact hosted pins (x86 ubuntu-24.04, arm64 ubuntu-24.04-arm) and the native
# matrix pin, checked per job.
HOSTED_JOB_RUNNERS = {
    'ci.yml': {'authz': 'ubuntu-24.04'},
    'gke-pr.yml': {**dict.fromkeys(('admit', 'legs', 'result'), 'ubuntu-24.04'),
                   **GKE_JOB_RUNNERS['gke-pr.yml']},
    'ci-post.yml': GKE_JOB_RUNNERS['ci-post.yml'],
    'docs-post.yml': {**GKE_JOB_RUNNERS['docs-post.yml'], 'build': HOSTED_X86_RUNNER},
    'native-live.yml': GKE_JOB_RUNNERS['native-live.yml'],
    'corpus-parity.yml': GKE_JOB_RUNNERS['corpus-parity.yml'],
    'docs.yml': {'authz': 'ubuntu-24.04', 'build': 'ubuntu-24.04'},
    'rerun-preempted.yml': {'rerun': 'ubuntu-24.04'},
    'prebuilt-hosted-diagnostic.yml': {'observe': 'ubuntu-24.04'},
    'macos.yml': {'build': HOSTED_MAC_RUNNER},
    MAC_PARITY_WORKFLOW: {'play': HOSTED_MATRIX_RUNNER, 'compare': HOSTED_X86_RUNNER,
                          'mac-archive': HOSTED_MAC_RUNNER, 'guide': HOSTED_MAC_RUNNER},
    'promote-baseline.yml': GKE_JOB_RUNNERS['promote-baseline.yml'],
    'release-ruleset-probe.yml': GKE_JOB_RUNNERS['release-ruleset-probe.yml'],
}
# Release/probe credential pins and ARM strategies remain isolated.
RELEASE_JOB_RUNNERS = {
    'release.yml': {'release': RELEASE_RUNNER, 'prebuilt': HOSTED_MATRIX_RUNNER,
                    'notify-hub': RELEASE_RUNNER},
    'release-ruleset-probe.yml': {'probe': PROTECTED_RUNNER},
    'promote-baseline.yml': {'promote': PROTECTED_RUNNER},
}
# Issue #768 moves only release and notify-hub to the standard hosted image. Keep
# this separate from RELEASE_JOB_RUNNERS so the old isolated form remains a
# valid, exact contract.
HOSTED_RELEASE_JOB_RUNNERS = {
    'release.yml': {'release': HOSTED_X86_RUNNER, 'notify-hub': HOSTED_X86_RUNNER},
}
# The split form has no matrix or protected build cell. These pins apply only
# to release.yml; its full inventory, headers and commands are checked below.
SPLIT_RELEASE_JOB_RUNNERS = {
    'release': HOSTED_X86_RUNNER, 'prebuilt-x86': HOSTED_X86_RUNNER,
    'prebuilt-arm': PREBUILT_ARM_RUNNER, 'upload': HOSTED_X86_RUNNER,
    'notify-hub': HOSTED_X86_RUNNER,
}
# Optional sets of the split form, each whole or absent: the jobs that build
# further files for the release, and the one that adds them to it or says which
# are missing. Neither upload nor notify-hub waits for them.
SPLIT_RELEASE_EXTRA_JOB_RUNNERS = {
    # The Mac archive, built on Apple silicon.
    'mac': {'prebuilt-macos': HOSTED_MAC_RUNNER, 'upload-macos': HOSTED_X86_RUNNER},
    # The ready programs for live prices.
    'live': {'prebuilt-live-x86': PREBUILT_LIVE_RUNNER, 'prebuilt-live-arm': PREBUILT_ARM_RUNNER,
             'upload-live': HOSTED_X86_RUNNER},
}


def _release_split_requested(jobs: dict[str, str]) -> bool:
    """Select the split checks even for incomplete or mixed split attempts."""
    return bool({'prebuilt-x86', 'prebuilt-arm', 'upload'} & jobs.keys())


def _release_extra_sets(jobs: dict[str, str]) -> list[str]:
    """The optional sets a workflow has; one job of a set asks for all its rules."""
    return [name for name, runners in SPLIT_RELEASE_EXTRA_JOB_RUNNERS.items()
            if runners.keys() & jobs.keys()]


def _split_release_runners(jobs: dict[str, str]) -> dict[str, str]:
    runners = dict(SPLIT_RELEASE_JOB_RUNNERS)
    for name in _release_extra_sets(jobs):
        runners.update(SPLIT_RELEASE_EXTRA_JOB_RUNNERS[name])
    return runners


# Credential-bearing jobs outside the release pins and gated docs build retain
# standard hosted labels. Existing hosted exceptions above are pinned separately.
STANDARD_RUNNERS = ('ubuntu-24.04', 'ubuntu-24.04-arm')
# Refuse paid labels everywhere, including pinned jobs, metadata and release matrices.
_LARGER_RUNNER_LABEL = re.compile(
    r'(?<![\w.-])(?:pf-linux-(?:x64|arm64)-\d+|[\w.-]+-(?:larger|xlarge|large))(?![\w.-])')
_LARGER_RUNNER_KEY = re.compile(r'(?<![\w.-])["\']?larger_runner["\']?[ \t]*:')
# Retired release labels remain refused by the runner pins as well. Neither
# spelling may grant an arbitrary workflow access to the isolated release pool.
_RELEASE_POOL_LABEL = re.compile(r'(?<![\w.-])(?:pf-ci-release|pf-gcp-(?:main|post))(?![\w.-])')
_RETIRED_VM_LABEL = re.compile(r'(?<![\w.-])pf-gcp-(?:main|post)(?![\w.-])')
# A docs-only change (scripts/ci_docs_only.py) skips the proof jobs. Each waits
# for authz and changes and skips only when changes succeeded and answered
# docs-only -- exactly the skip the build aggregate accepts -- so a failed or
# unanswered classification runs it.
# Every CI round fits 15 minutes (owner rule; 2026-11-13): ci-post keeps the smoke
# legs and the subset parity; the full profiles run in the lab's verify.
PROOF_JOBS = {'smoke': 'SMOKE_RESULT', 'smoke-arm': 'ARM_SMOKE_RESULT',
              'sanitizers': 'SANITIZER_RESULT', 'corpus-parity-subset': 'PARITY_RESULT'}
# ci-post's smoke jobs: the hosted platform each one names and the machine it requires.
SMOKE_JOBS = {'smoke': ('ubuntu-24.04', 'x86_64'), 'smoke-arm': ('ubuntu-24.04-arm', 'aarch64')}
SMOKE_STRATEGY = ('    strategy:\n'
                  '      fail-fast: false\n'
                  '      matrix:\n'
                  '        build_type: [Release, Debug]\n')
POST_ALWAYS_JOBS = {NATIVE_X86_JOB: 'X86_GCC133_RESULT'}
POST_PROOF_JOBS = {**PROOF_JOBS, **POST_ALWAYS_JOBS}
PR_PROOF_JOBS = {'build': 'BUILD_RESULT', 'build-debug': 'DEBUG_RESULT',
                 'corpus-parity-subset': 'PARITY_RESULT'}
PR_ARM_PROOF_JOBS = {'build': 'BUILD_RESULT', 'build-debug': 'DEBUG_RESULT',
                     'build-arm': 'ARM_RESULT', 'corpus-parity-subset': 'PARITY_RESULT'}
HEAVY_JOBS = frozenset(('sanitizers', 'kernel-only', 'native-live', 'corpus-parity'))
AUTHZ_SUCCESS = "${{ needs.authz.result == 'success' }}"
AUTHZ_ALWAYS = "${{ always() && needs.authz.result == 'success' }}"
PREFLIGHT_IF = "${{ !github.event.pull_request.draft && (always() && needs.authz.result == 'success') }}"
AUTHZ_FULL_SUCCESS = "${{ needs.authz.result == 'success' && github.event_name != 'pull_request' }}"
DOCS_ONLY_SKIP = ("${{ always() && needs.authz.result == 'success' && (needs.changes.result != 'success' || "
                  "needs.changes.outputs.docs_only != 'true') }}")
# Only the scheduling hint comes from changes. The aggregate recomputes this
# class from the event-bound API diff inside its own job.
GITHUB_ONLY_SKIP = ("${{ !github.event.pull_request.draft && (always() && needs.authz.result == 'success' && "
                    "(needs.changes.result != 'success' || "
                    "(needs.changes.outputs.docs_only != 'true' && (github.event_name != 'pull_request' || "
                    "needs.changes.outputs.github_only != 'true')))) }}")
HEAVY_SKIP = DOCS_ONLY_SKIP
SLOW_PREFLIGHT_IF = AUTHZ_ALWAYS
BUILD_VERIFY_RUN = ' '.join(r'''|
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
-DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DPINEFORGE_VERSION_SOURCE=FILE \
-DPython3_EXECUTABLE="$(command -v python3)" -DPINEFORGE_BUILD_TESTS=ON \
-DPINEFORGE_BUILD_SOURCE_LAYER=ON -DPINEFORGE_BUILD_TUTORIAL=OFF \
-DPINEFORGE_BUILD_LIVE_RUNNER=OFF -DPINEFORGE_BUILD_CORPUS_STRATEGIES=OFF \
-DPINEFORGE_BUILD_EXAMPLES=OFF -DPINEFORGE_REQUIRE_ABI_RECEIPTS=OFF \
-DCMAKE_CXX_COMPILER_LAUNCHER=ccache -DCMAKE_C_COMPILER_LAUNCHER=ccache
cmake --build build --target pineforge_pr_smoke --parallel "$(getconf _NPROCESSORS_ONLN)"
ctest --test-dir build -L '^fast$' --output-on-failure --no-tests=error \
--parallel "$(getconf _NPROCESSORS_ONLN)" --timeout 0 --output-junit build/ctest-junit.xml
'''.splitlines())
# ci-post's smoke legs run the gke-pr smoke command for their matrix build type.
SMOKE_VERIFY_RUN = BUILD_VERIFY_RUN.replace(' --timeout 0', '').replace(
    '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_BUILD_TYPE="$BUILD_TYPE"')
# The same smoke under ASan and UBSan, with ci_verify.py's sanitizers build flags
# (PINEFORGE_ENABLE_SANITIZERS, -g1) and run options (SANITIZER_RUN_ENV).
SANITIZER_SMOKE_RUN = ' '.join(r'''|
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug \
-DPINEFORGE_ENABLE_SANITIZERS=ON -DCMAKE_C_FLAGS_DEBUG=-g1 -DCMAKE_CXX_FLAGS_DEBUG=-g1 \
-DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DPINEFORGE_VERSION_SOURCE=FILE \
-DPython3_EXECUTABLE="$(command -v python3)" -DPINEFORGE_BUILD_TESTS=ON \
-DPINEFORGE_BUILD_SOURCE_LAYER=ON -DPINEFORGE_BUILD_TUTORIAL=OFF \
-DPINEFORGE_BUILD_LIVE_RUNNER=OFF -DPINEFORGE_BUILD_CORPUS_STRATEGIES=OFF \
-DPINEFORGE_BUILD_EXAMPLES=OFF -DPINEFORGE_REQUIRE_ABI_RECEIPTS=OFF \
-DCMAKE_CXX_COMPILER_LAUNCHER=ccache -DCMAKE_C_COMPILER_LAUNCHER=ccache
cmake --build build-asan --target pineforge_pr_smoke --parallel "$(getconf _NPROCESSORS_ONLN)"
ctest --test-dir build-asan -L '^fast$' --output-on-failure --no-tests=error \
--parallel "$(getconf _NPROCESSORS_ONLN)" --output-junit build-asan/ctest-junit.xml
'''.splitlines())
SANITIZER_SMOKE_ENV = ['          ASAN_OPTIONS: detect_leaks=1:halt_on_error=1:abort_on_error=1',
                       '          UBSAN_OPTIONS: print_stacktrace=1:halt_on_error=1']
# What every ci-post smoke job installs: the gke-pr smoke's packages, nothing more.
SMOKE_INSTALL_RUN = ('| sudo apt-get update sudo DEBIAN_FRONTEND=noninteractive apt-get install -y '
                     'libeigen3-dev tzdata-legacy ccache')
GKE_PROOF_IF = ("${{ needs.admit.outputs.allowed == 'true' && "
                "needs.admit.outputs.docs_only != 'true' && "
                "needs.admit.outputs.github_only != 'true' }}")
NATIVE_X86_PR_IF = "${{ needs.admit.outputs.allowed == 'true' }}"
# The docs-only shape: the x86 build also skips a head admit classified docs-only,
# and only paired with the result step that accepts that skip (and nothing else).
NATIVE_X86_PR_DOCS_SKIP_IF = ("${{ needs.admit.outputs.allowed == 'true' && "
                              "needs.admit.outputs.docs_only != 'true' }}")
GKE_ARM_PROOF_IF = GKE_PROOF_IF.replace(
    ' }}', " && needs.admit.outputs.arm_relevant == 'true' }}")
GKE_PREFLIGHT_TIER = ("${{ (needs.admit.outputs.docs_only == 'true' || "
                      "needs.admit.outputs.github_only == 'true') && 'github-only' || 'fast' }}")
GKE_IDENTITY_RUN = ' '.join(r'''|
set -euo pipefail
fail() { echo "::error title=gke-pr admission::$1"; exit 1; }
test "$HEAD_REPO" = "$REPO" || fail "head repository is not this repository"
test "$HEAD_IS_FORK" = false || fail "pull request is a fork"
test "$DRAFT" = false || fail "pull request is a draft"
test "$BASE_REF" = main || fail "base is not main"
printf '%s\n' "$BASE_SHA" "$HEAD_SHA" | grep -Eq '^[0-9a-f]{40}$' || fail "payload SHA is invalid"
test "$PR_NUMBER" -gt 0 || fail "pull request number is invalid"
for login in "$PR_AUTHOR" "$TRIGGERING_ACTOR" "$ACTOR"; do
test -n "$login" || fail "an actor login is missing"
case " $ALLOWED_BOTS " in
*" $login "*) ;;
*)
permission=$(gh api "repos/$REPO/collaborators/$login/permission" --jq .permission 2>/dev/null) \
|| fail "permission lookup failed for $login"
case "$permission" in
admin|maintain|write) ;;
*) fail "$login does not have write permission" ;;
esac
;;
esac
done
state=$(gh api "repos/$REPO/pulls/$PR_NUMBER" --jq .state) || fail "live pull request read failed"
draft=$(gh api "repos/$REPO/pulls/$PR_NUMBER" --jq .draft) || fail "live draft read failed"
live_head=$(gh api "repos/$REPO/pulls/$PR_NUMBER" --jq .head.sha) || fail "live head read failed"
live_base=$(gh api "repos/$REPO/pulls/$PR_NUMBER" --jq .base.ref) || fail "live base read failed"
live_repo=$(gh api "repos/$REPO/pulls/$PR_NUMBER" --jq .head.repo.full_name) || fail "live repository read failed"
test "$state" = open || fail "pull request is not open"
test "$draft" = false || fail "live pull request is a draft"
test "$live_head" = "$HEAD_SHA" || fail "live head differs from the event head"
test "$live_base" = main || fail "live base is not main"
test "$live_repo" = "$REPO" || fail "live head repository differs from this repository"
{
echo "base_sha=$BASE_SHA"
echo "head_sha=$HEAD_SHA"
} >> "$GITHUB_OUTPUT"
'''.splitlines())
GKE_LEGS_STEP = '''      - name: Require every proof leg
        env:
          BUILD_RESULT: ${{ needs.build.result }}
          DEBUG_RESULT: ${{ needs.build-debug.result }}
          X86_RESULT: ${{ needs.build-x86-gcc133.result }}
          PARITY_RESULT: ${{ needs.corpus-parity-subset.result }}
        run: |
          set -euo pipefail
          test "$BUILD_RESULT" = success
          test "$DEBUG_RESULT" = success
          test "$X86_RESULT" = success
          test "$PARITY_RESULT" = success
'''
GKE_RESULT_STEP = '''      - name: Require an independently consistent successful result
        if: always()
        env:
          ADMIT_RESULT: ${{ needs.admit.result }}
          ALLOWED: ${{ needs.admit.outputs.allowed }}
          PREFLIGHT_RESULT: ${{ needs.preflight.result }}
          X86_RESULT: ${{ needs.build-x86-gcc133.result }}
          LEGS_RESULT: ${{ needs.legs.result }}
          ADMIT_DOCS_ONLY: ${{ needs.admit.outputs.docs_only }}
          ADMIT_GITHUB_ONLY: ${{ needs.admit.outputs.github_only }}
          SECOND_DOCS_ONLY: ${{ steps.second-classify.outputs.docs_only }}
          SECOND_GITHUB_ONLY: ${{ steps.second-classify.outputs.github_only }}
          CODE_EXTENSION: ${{ steps.veto.outputs.code_extension }}
        run: |
          set -euo pipefail
          fail() { echo "::error title=gke-pr result::$1"; exit 1; }
          test "$ADMIT_RESULT" = success || fail "admission refused"
          test "$ALLOWED" = true || fail "admission did not allow the head"
          test "$PREFLIGHT_RESULT" = success || fail "preflight did not pass"
          test "$X86_RESULT" = success || fail "native x86 GNU 13.3.0 build did not pass"
          test "$SECOND_DOCS_ONLY" = "$ADMIT_DOCS_ONLY" || fail "docs-only classification changed"
          test "$SECOND_GITHUB_ONLY" = "$ADMIT_GITHUB_ONLY" || fail "github-only classification changed"
          test "$CODE_EXTENSION" != true || {
            test "$ADMIT_DOCS_ONLY" != true || fail "code extension vetoed docs-only classification"
            test "$ADMIT_GITHUB_ONLY" != true || fail "code extension vetoed github-only classification"
          }
          if test "$ADMIT_DOCS_ONLY" = true || test "$ADMIT_GITHUB_ONLY" = true; then
            test "$LEGS_RESULT" = skipped || fail "proof legs were not skipped for a classified documentation class"
          else
            test "$LEGS_RESULT" = success || fail "proof legs did not pass"
          fi
'''
# Verbatim #701 gate bodies. The old bodies above remain the OLD variant.
GKE_ARM_LEGS_STEP = '''      - name: Require every proof leg
        env:
          BUILD_RESULT: ${{ needs.build.result }}
          DEBUG_RESULT: ${{ needs.build-debug.result }}
          ARM_RESULT: ${{ needs.build-arm.result }}
          X86_RESULT: ${{ needs.build-x86-gcc133.result }}
          ARM_RELEVANT: ${{ needs.admit.outputs.arm_relevant }}
          PARITY_RESULT: ${{ needs.corpus-parity-subset.result }}
        run: |
          set -euo pipefail
          arm_passed() {
            case "$1:$2" in
              true:success|false:success|false:skipped) return 0 ;;
              *) return 1 ;;
            esac
          }
          test "$BUILD_RESULT" = success
          test "$DEBUG_RESULT" = success
          arm_passed "$ARM_RELEVANT" "$ARM_RESULT"
          test "$X86_RESULT" = success
          test "$PARITY_RESULT" = success
'''
GKE_ARM_RESULT_STEP = '''      - name: Require an independently consistent successful result
        if: always()
        env:
          ADMIT_RESULT: ${{ needs.admit.result }}
          ALLOWED: ${{ needs.admit.outputs.allowed }}
          PREFLIGHT_RESULT: ${{ needs.preflight.result }}
          X86_RESULT: ${{ needs.build-x86-gcc133.result }}
          LEGS_RESULT: ${{ needs.legs.result }}
          ADMIT_DOCS_ONLY: ${{ needs.admit.outputs.docs_only }}
          ADMIT_GITHUB_ONLY: ${{ needs.admit.outputs.github_only }}
          ADMIT_ARM_RELEVANT: ${{ needs.admit.outputs.arm_relevant }}
          SECOND_DOCS_ONLY: ${{ steps.second-classify.outputs.docs_only }}
          SECOND_GITHUB_ONLY: ${{ steps.second-classify.outputs.github_only }}
          SECOND_ARM_RELEVANT: ${{ steps.second-classify.outputs.arm_relevant }}
          CODE_EXTENSION: ${{ steps.veto.outputs.code_extension }}
        run: |
          set -euo pipefail
          fail() { echo "::error title=gke-pr result::$1"; exit 1; }
          test "$ADMIT_RESULT" = success || fail "admission refused"
          test "$ALLOWED" = true || fail "admission did not allow the head"
          test "$PREFLIGHT_RESULT" = success || fail "preflight did not pass"
          test "$X86_RESULT" = success || fail "native x86 GNU 13.3.0 build did not pass"
          test "$SECOND_DOCS_ONLY" = "$ADMIT_DOCS_ONLY" || fail "docs-only classification changed"
          test "$SECOND_GITHUB_ONLY" = "$ADMIT_GITHUB_ONLY" || fail "github-only classification changed"
          test "$SECOND_ARM_RELEVANT" = "$ADMIT_ARM_RELEVANT" || fail "arm relevance classification changed"
          case "$ADMIT_ARM_RELEVANT" in
            true|false) ;;
            *) fail "arm relevance classification is unanswered" ;;
          esac
          test "$CODE_EXTENSION" != true || {
            test "$ADMIT_DOCS_ONLY" != true || fail "code extension vetoed docs-only classification"
            test "$ADMIT_GITHUB_ONLY" != true || fail "code extension vetoed github-only classification"
          }
          if test "$ADMIT_DOCS_ONLY" = true || test "$ADMIT_GITHUB_ONLY" = true; then
            test "$LEGS_RESULT" = skipped || fail "proof legs were not skipped for a classified documentation class"
          else
            test "$LEGS_RESULT" = success || fail "proof legs did not pass"
          fi
'''
_GKE_CORPUS_RESULT_INSERTIONS = (
    ('          X86_RESULT: ${{ needs.build-x86-gcc133.result }}\n',
     '          CORPUS_RESULT: ${{ needs.corpus-gitlink-result.result }}\n'),
    ('          test "$X86_RESULT" = success || fail "native x86 GNU 13.3.0 build did not pass"\n',
     '          test "$CORPUS_RESULT" = success || fail "corpus validation did not pass"\n'),
)
for _result_template in (GKE_RESULT_STEP, GKE_ARM_RESULT_STEP):
    for _anchor, _addition in _GKE_CORPUS_RESULT_INSERTIONS:
        assert _result_template.count(_anchor) == 1, 'corpus result insertion anchor drifted'
GKE_CORPUS_RESULT_STEP = GKE_RESULT_STEP
GKE_ARM_CORPUS_RESULT_STEP = GKE_ARM_RESULT_STEP
for _anchor, _addition in _GKE_CORPUS_RESULT_INSERTIONS:
    GKE_CORPUS_RESULT_STEP = GKE_CORPUS_RESULT_STEP.replace(_anchor, _anchor + _addition, 1)
    GKE_ARM_CORPUS_RESULT_STEP = GKE_ARM_CORPUS_RESULT_STEP.replace(_anchor, _anchor + _addition, 1)
_X86_SUCCESS_LINE = _GKE_CORPUS_RESULT_INSERTIONS[1][0]
_X86_DOCS_SKIP_LINES = (
    '          if test "$ADMIT_DOCS_ONLY" = true; then\n'
    '            test "$X86_RESULT" = skipped || fail "native x86 GNU 13.3.0 build was not skipped '
    'for a docs-only head"\n'
    '          else\n'
    '  ' + _X86_SUCCESS_LINE +
    '          fi\n')


def x86_docs_skip_result_step(template: str) -> str:
    """The result step paired with NATIVE_X86_PR_DOCS_SKIP_IF: a skipped x86 build
    passes only when admit classified the head docs-only; any other head still
    needs the build's success, exactly as in ``template``."""
    return template.replace(_X86_SUCCESS_LINE, _X86_DOCS_SKIP_LINES, 1)
BUILD_CACHE_KEY = 'ccache-main-${{ runner.os }}-${{ runner.arch }}-${{ matrix.build_type }}-'
PREFLIGHT_LINTER_RUN = ' '.join(r'''|
set -euo pipefail
sudo apt-get update
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y shellcheck
tools_dir="$RUNNER_TEMP/pineforge-actionlint"
mkdir -p "$tools_dir"
archive="$tools_dir/actionlint.tar.gz"
curl --fail --location --proto '=https' --tlsv1.2 \
"https://github.com/rhysd/actionlint/releases/download/v${ACTIONLINT_VERSION}/actionlint_${ACTIONLINT_VERSION}_linux_amd64.tar.gz" \
--output "$archive"
echo "${ACTIONLINT_SHA256}  ${archive}" | sha256sum -c -
tar -xzf "$archive" -C "$tools_dir" actionlint
echo "$tools_dir" >> "$GITHUB_PATH"'''.splitlines())
# These stages execute compiler/build controls or need the separately installed
# pytest dependency. The rest are source/documentation/policy checks. A local
# unfiltered invocation retains every stage; CI runs both disjoint tiers.
SLOW_PREFLIGHT_STAGES = frozenset((
    'verifier-tests', 'kernel-residuals-tests',
    'unittest-shards-tests', 'run-json-harness-tests', 'promote-guard-lookup-tests',
))
GITHUB_ONLY_PREFLIGHT_STAGES = frozenset((
    'shellcheck-version', 'actionlint-runner-labels', 'runner-allowlist', 'workflow-lint',
    'ci-workflow-contract', 'docs-workflow-contract', 'docs-workflow-contract-tests',
    'public-text-added-tests', 'public-text-added',
))
ADMIT_RULE_STAGES = (
    'actionlint',
    'gke-pr-rules',
    'runner-labels',
    'credential-and-cache-rules',
)
ADMIT_MAX_LINE = 4096
ADMIT_MAX_LINES = 20000
ADMIT_MAX_DEPTH = 40
ADMIT_MAX_FILE_BYTES = 1024 * 1024
ADMIT_MAX_TOTAL_BYTES = 4 * 1024 * 1024
ADMIT_MAX_FILES = 100
TRUSTED_CACHE_FILES = frozenset((
    'ci-post.yml', 'native-live.yml', 'corpus-parity.yml',
    'docs-post.yml', 'release.yml',
    'promote-baseline.yml', 'release-ruleset-probe.yml',
    '.github/actions/setup-live-curl/action.yml',
))
DOCS_PR_TRIGGER = "  pull_request:\n    paths-ignore: ['.github/**']\n"
FAST_TEST_REGISTRATION = '''foreach(_pf_fast_test IN LISTS PINEFORGE_PR_FAST_TESTS)
    if(PINEFORGE_BUILD_SOURCE_LAYER AND (NOT TEST ${_pf_fast_test} OR NOT TARGET ${_pf_fast_test}))
        message(FATAL_ERROR "PR fast row or executable is missing: ${_pf_fast_test}")
    endif()
    if(TEST ${_pf_fast_test})
        get_test_property(${_pf_fast_test} DISABLED _pf_fast_disabled)
        get_test_property(${_pf_fast_test} SKIP_RETURN_CODE _pf_fast_skip_code)
        get_test_property(${_pf_fast_test} SKIP_REGULAR_EXPRESSION _pf_fast_skip_regex)
        get_test_property(${_pf_fast_test} LABELS _pf_fast_labels)
        if(_pf_fast_disabled OR NOT _pf_fast_skip_code STREQUAL "NOTFOUND"
                OR NOT _pf_fast_skip_regex STREQUAL "NOTFOUND"
                OR "slow" IN_LIST _pf_fast_labels OR "private_fixtures" IN_LIST _pf_fast_labels)
            message(FATAL_ERROR "PR fast row must execute without skips: ${_pf_fast_test}")
        endif()
        set_property(TEST ${_pf_fast_test} APPEND PROPERTY LABELS fast)
    endif()
endforeach()
get_directory_property(_pf_registered_tests TESTS)
foreach(_pf_registered_test IN LISTS _pf_registered_tests)
    get_test_property(${_pf_registered_test} LABELS _pf_registered_test_labels)
    if("fast" IN_LIST _pf_registered_test_labels AND NOT _pf_registered_test IN_LIST PINEFORGE_PR_FAST_TESTS)
        message(FATAL_ERROR
            "test labeled fast is not in PINEFORGE_PR_FAST_TESTS, so pineforge_pr_smoke never builds it: ${_pf_registered_test}")
    endif()
endforeach()
if(PINEFORGE_BUILD_SOURCE_LAYER)
    add_custom_target(pineforge_pr_smoke DEPENDS ${PINEFORGE_PR_FAST_TESTS})
endif()
'''
# The complete canon step, including its env, comments and shell, byte for byte.
# PR-only ALLOWED_BOTS is dependabot[bot] and pineforge-app[bot]. No local canon
# file is needed on CI runners. Changing the script requires a new canon pin.
AUTHZ_STEP_SHA256 = 'faa0ceb33aae85dfda0377b24a0cba6d783e60d6be7ff17dd15a941936d7b7de'
# Scoped CI workflows bind this canon header byte for byte, including the
# hosted runner line and comma spacing. The release probe pins executable lines.
AUTHZ_JOB_HEADER = '''    name: authz
    runs-on: ubuntu-24.04
    permissions: {}
'''
AUTHZ_REFUSE_STEP = '''      - name: Refuse an unauthorised run before anything else
        if: ${{ needs.authz.result != 'success' }}
        run: |
          echo "::error::authz did not pass; nothing of this run's code is checked out or run"
          exit 1
'''
# The classification step, exactly: the base's copy of the rule judges the
# change, a base without one runs every job, and the answer is the script's.
CLASSIFY_STEP = """      - name: Classify the change
        id: classify
        env:
          PR_HEAD_SHA: ${{ github.event.pull_request.head.sha }}
          PUSH_BEFORE: ${{ github.event.before }}
          PUSH_FORCED: ${{ github.event.forced }}
        run: |
          if git show HEAD^1:scripts/ci_docs_only.py > "$RUNNER_TEMP/ci_docs_only.py"; then
            python3 "$RUNNER_TEMP/ci_docs_only.py" --root . --github-output "$GITHUB_OUTPUT"
          else
            echo "not docs-only: the base holds no scripts/ci_docs_only.py"
            echo "docs_only=false" >> "$GITHUB_OUTPUT"
          fi
"""
PREFLIGHT_TIER = ("${{ github.event_name == 'pull_request' && needs.changes.result == 'success' && "
                  "needs.changes.outputs.github_only == 'true' && 'github-only' || 'fast' }}")
# This is the only non-authz token reader allowed by the CI contract. The same
# step schedules jobs in changes and independently proves skips in build-gate.
# It executes inline without checkout, validates both rename paths, every page
# and the live head/base/count before and after reading the PR diff.
GITHUB_ONLY_STEP = r'''      - name: Read the PR diff independently
        id: github-only
        shell: python3 {0}
        env:
          GH_TOKEN: ${{ github.token }}
        run: |
          import json
          import os
          from pathlib import Path
          import re
          from urllib.request import Request, urlopen

          github_only = False
          if os.environ["GITHUB_EVENT_NAME"] == "pull_request":
              event = json.loads(Path(os.environ["GITHUB_EVENT_PATH"]).read_text())
              pr = event["pull_request"]
              number = event["number"]
              repo = os.environ["GITHUB_REPOSITORY"]
              head, base = pr["head"]["sha"], pr["base"]["sha"]
              if (type(number) is not int or number <= 0 or pr["number"] != number
                      or event["repository"]["full_name"] != repo
                      or not re.fullmatch(r"[0-9a-f]{40}", head)
                      or not re.fullmatch(r"[0-9a-f]{40}", base)):
                  raise ValueError("missing or invalid PR identity")
              endpoint = os.environ["GITHUB_API_URL"].rstrip("/") + f"/repos/{repo}/pulls/{number}"

              def api(url):
                  request = Request(url, headers={
                      "Authorization": "Bearer " + os.environ["GH_TOKEN"],
                      "Accept": "application/vnd.github+json",
                      "X-GitHub-Api-Version": "2022-11-28",
                  })
                  with urlopen(request) as response:
                      return json.load(response)

              def snapshot():
                  current = api(endpoint)
                  if (current["number"] != number or current["head"]["sha"] != head
                          or current["base"]["sha"] != base):
                      raise ValueError("PR changed since this event; rerun CI")
                  count = current["changed_files"]
                  if type(count) is not int or not 0 < count <= 3000:
                      raise ValueError("empty or incomplete PR diff")
                  return count

              def path(value):
                  if (not isinstance(value, str) or not value
                          or any(ord(char) < 32 for char in value) or "\\" in value
                          or any(part in ("", ".", "..") for part in value.split("/"))):
                      raise ValueError("unreadable PR path")
                  return value

              count = snapshot()
              paths, filenames = [], set()
              for page in range(1, (count + 99) // 100 + 1):
                  rows = api(endpoint + f"/files?per_page=100&page={page}")
                  if not isinstance(rows, list) or len(rows) != min(100, count - len(filenames)):
                      raise ValueError("missing or truncated PR files page")
                  for row in rows:
                      filename = path(row["filename"])
                      if filename in filenames or row["status"] not in (
                              "added", "modified", "removed", "renamed", "copied", "changed", "unchanged"):
                          raise ValueError("duplicate or unreadable PR file")
                      filenames.add(filename)
                      paths.append(filename)
                      if row["status"] == "renamed" or "previous_filename" in row:
                          paths.append(path(row["previous_filename"]))
              if len(filenames) != count or snapshot() != count:
                  raise ValueError("PR diff changed while reading files")
              github_only = bool(paths) and all(value.startswith(".github/") for value in paths)
          with open(os.environ["GITHUB_OUTPUT"], "a") as output:
              output.write("github_only=" + str(github_only).lower() + "\n")
'''
_CONTINUE_ON_ERROR = re.compile(r'\s*(?:-\s+)?["\']?continue-on-error["\']?\s*:')
# SEC846: an independent literal pins the promotion-specific canon variant.
# Only the read scopes needed for API resolution are granted. No checkout,
# secrets, inherited OIDC, job skip or error suppression may be inserted.
# Include the header, comments and separator exactly;
# the codegen and campaign pins must carry this same literal, without repo edits.
PROMOTE_GUARD = r'''  promote-guard:
    name: promote-guard
    runs-on: ubuntu-24.04
    # Resolution reads pull request records and the pushed commit's file list:
    # a private repo needs both grants for them. No secrets or OIDC here.
    permissions:
      contents: read
      pull-requests: read
    outputs:
      ok: ${{ steps.authorize.outputs.ok }}
      merge_sha: ${{ steps.pr.outputs.merge_sha }}
      head_sha: ${{ steps.pr.outputs.head_sha }}
      pr_number: ${{ steps.pr.outputs.pr_number }}
      pr_url: ${{ steps.pr.outputs.pr_url }}
      merged_at: ${{ steps.pr.outputs.merged_at }}
    steps:
      - name: Resolve the merged PR
        id: pr
        env:
          GH_TOKEN: ${{ github.token }}
          EVENT_NAME: ${{ github.event_name }}
          REPO: ${{ github.repository }}
          REF: ${{ github.ref }}
          SHA: ${{ github.sha }}
          INPUT_MERGE_SHA: ${{ github.event.inputs.merge_commit }}
          INPUT_HEAD_SHA: ${{ github.event.inputs.head_sha }}
          INPUT_PR_NUMBER: ${{ github.event.inputs.pr_number }}
          INPUT_PR_URL: ${{ github.event.inputs.pr_url }}
          INPUT_MERGED_AT: ${{ github.event.inputs.merged_at }}
          # The push event's actor, never the commit's author or committer.
          PUSH_ACTOR: ${{ github.actor }}
          # The commit main pointed at before this push.
          BEFORE: ${{ github.event.before }}
        run: |
          set -euo pipefail
          fail() { echo "::error title=authz::$1"; echo "authz: REFUSED: $1" >> "$GITHUB_STEP_SUMMARY"; exit 1; }
          [ "$REF" = refs/heads/main ] || fail "baseline promotion requires refs/heads/main"
          case "$EVENT_NAME" in
            workflow_dispatch)
              [[ "$INPUT_MERGE_SHA" =~ ^[0-9a-f]{40}$ ]] ||
                fail "merge_commit must be exactly 40 lowercase hexadecimal characters"
              [[ "$INPUT_HEAD_SHA" =~ ^[0-9a-f]{40}$ ]] ||
                fail "head_sha must be exactly 40 lowercase hexadecimal characters"
              [[ "$INPUT_PR_NUMBER" =~ ^[1-9][0-9]*$ ]] ||
                fail "pr_number must be a positive decimal integer"
              expected_pr_url="https://github.com/$REPO/pull/$INPUT_PR_NUMBER"
              [ "$INPUT_PR_URL" = "$expected_pr_url" ] ||
                fail "pr_url must equal $expected_pr_url"
              [[ "$INPUT_MERGED_AT" =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$ ]] ||
                fail "merged_at must be an ISO-8601 UTC timestamp in YYYY-MM-DDTHH:MM:SSZ form"
              if ! dispatch_pr=$(gh api "repos/$REPO/pulls/$INPUT_PR_NUMBER"); then
                fail "pr_number API lookup failed"
              fi
              [[ -n "${dispatch_pr//[[:space:]]/}" ]] ||
                fail "pr_number API lookup returned an empty response"
              if ! python3 - "$INPUT_PR_NUMBER" 3<<<"$dispatch_pr" <<'PY'
          import json
          import sys

          def reject_constant(value):
              raise ValueError(f"invalid JSON constant: {value}")

          try:
              with open(3, encoding="utf-8") as stream:
                  pr = json.load(stream, parse_constant=reject_constant)
          except (OSError, RecursionError, ValueError):
              raise SystemExit(1)
          number = pr.get("number") if isinstance(pr, dict) else None
          if not (type(number) is int and number == int(sys.argv[1])):
              raise SystemExit(1)
          PY
              then
                fail "pr_number does not match the PR API response"
              fi
              if ! python3 - 3<<<"$dispatch_pr" <<'PY'
          import json

          def reject_constant(value):
              raise ValueError(f"invalid JSON constant: {value}")

          try:
              with open(3, encoding="utf-8") as stream:
                  pr = json.load(stream, parse_constant=reject_constant)
          except (OSError, RecursionError, ValueError):
              raise SystemExit(1)
          if not (isinstance(pr, dict) and pr.get("merged") is True):
              raise SystemExit(1)
          PY
              then
                fail "pr_number API record is not merged"
              fi
              if ! python3 - "$INPUT_MERGE_SHA" 3<<<"$dispatch_pr" <<'PY'
          import json
          import sys

          def reject_constant(value):
              raise ValueError(f"invalid JSON constant: {value}")

          try:
              with open(3, encoding="utf-8") as stream:
                  pr = json.load(stream, parse_constant=reject_constant)
          except (OSError, RecursionError, ValueError):
              raise SystemExit(1)
          if not (isinstance(pr, dict) and pr.get("merge_commit_sha") == sys.argv[1]):
              raise SystemExit(1)
          PY
              then
                fail "merge_commit does not match the PR merge_commit_sha"
              fi
              if ! python3 - "$INPUT_HEAD_SHA" 3<<<"$dispatch_pr" <<'PY'
          import json
          import sys

          def reject_constant(value):
              raise ValueError(f"invalid JSON constant: {value}")

          try:
              with open(3, encoding="utf-8") as stream:
                  pr = json.load(stream, parse_constant=reject_constant)
          except (OSError, RecursionError, ValueError):
              raise SystemExit(1)
          if not (
              isinstance(pr, dict)
              and isinstance(pr.get("head"), dict)
              and pr["head"].get("sha") == sys.argv[1]
          ):
              raise SystemExit(1)
          PY
              then
                fail "head_sha does not match the PR head.sha"
              fi
              if ! python3 - 3<<<"$dispatch_pr" <<'PY'
          import json

          def reject_constant(value):
              raise ValueError(f"invalid JSON constant: {value}")

          try:
              with open(3, encoding="utf-8") as stream:
                  pr = json.load(stream, parse_constant=reject_constant)
          except (OSError, RecursionError, ValueError):
              raise SystemExit(1)
          if not (
              isinstance(pr, dict)
              and isinstance(pr.get("base"), dict)
              and pr["base"].get("ref") == "main"
          ):
              raise SystemExit(1)
          PY
              then
                fail "pr_number API record does not use base main"
              fi
              if ! python3 - "$INPUT_MERGED_AT" 3<<<"$dispatch_pr" <<'PY'
          import json
          import sys

          def reject_constant(value):
              raise ValueError(f"invalid JSON constant: {value}")

          try:
              with open(3, encoding="utf-8") as stream:
                  pr = json.load(stream, parse_constant=reject_constant)
          except (OSError, RecursionError, ValueError):
              raise SystemExit(1)
          if not (isinstance(pr, dict) and pr.get("merged_at") == sys.argv[1]):
              raise SystemExit(1)
          PY
              then
                fail "merged_at does not match the PR merged_at"
              fi
              if ! dispatch_pulls=$(gh api --paginate --slurp \
                "repos/$REPO/commits/$INPUT_MERGE_SHA/pulls?per_page=100"); then
                fail "merge_commit API lookup failed"
              fi
              [[ -n "${dispatch_pulls//[[:space:]]/}" ]] ||
                fail "merge_commit API lookup returned an empty response"
              if ! python3 - "$INPUT_PR_NUMBER" 3<<<"$dispatch_pulls" <<'PY'
          import json
          import sys

          def reject_constant(value):
              raise ValueError(f"invalid JSON constant: {value}")

          try:
              with open(3, encoding="utf-8") as stream:
                  pages = json.load(stream, parse_constant=reject_constant)
          except (OSError, RecursionError, ValueError):
              raise SystemExit(1)
          pulls = (
              [pr for page in pages for pr in page]
              if isinstance(pages, list) and all(isinstance(page, list) for page in pages)
              else []
          )
          if not (
              isinstance(pages, list)
              and all(isinstance(page, list) for page in pages)
              and len(pulls) == 1
              and isinstance(pulls[0], dict)
              and type(pulls[0].get("number")) is int
              and pulls[0].get("number") == int(sys.argv[1])
          ):
              raise SystemExit(1)
          PY
              then
                fail "merge_commit must list exactly pull request $INPUT_PR_NUMBER"
              fi
              printf '%s\n' "merge_sha=$INPUT_MERGE_SHA" "head_sha=$INPUT_HEAD_SHA" \
                "pr_number=$INPUT_PR_NUMBER" "pr_url=$INPUT_PR_URL" \
                "merged_at=$INPUT_MERGED_AT" "ok=true" >> "$GITHUB_OUTPUT"
              exit 0 ;;
            push) ;;
            *) fail "event $EVENT_NAME does not run baseline promotion (only push and workflow_dispatch are allowed)" ;;
          esac
          # Only an empty association result may be eventually consistent.
          for attempt in 1 2 3; do
            # Search every page: a second match must defer, never pick a PR.
            pulls=$(gh api --paginate --slurp \
              "repos/$REPO/commits/$SHA/pulls?per_page=100")
            lookup_status=0
            python3 - 3<<<"$pulls" <<'PY' || lookup_status=$?
          import json
          import os
          import re
          import subprocess

          def skip(reason):
              print(f"::notice::{reason}; skipping")
              with open(os.environ["GITHUB_OUTPUT"], "a", encoding="utf-8") as output:
                  output.write("ok=false\n")

          def fail(reason):
              print(f"::error title=authz::{reason}")
              with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as summary:
                  summary.write(f"authz: REFUSED: {reason}\n")
              raise SystemExit(1)

          def reject_constant(value):
              raise ValueError(f"invalid JSON constant: {value}")

          def field(obj, *keys):
              for key in keys:
                  obj = obj.get(key) if isinstance(obj, dict) else None
              if (not isinstance(obj, str) or not obj.strip()
                      or any(ord(char) < 32 for char in obj)):
                  fail("empty or unreadable PR field: " + ".".join(keys))
              return obj

          sha = os.environ["SHA"]
          if not re.fullmatch(r"[0-9a-f]{40}", sha):
              fail("empty or unreadable pushed SHA")
          try:
              pages = json.loads(open(3, encoding="utf-8").read(), parse_constant=reject_constant)
          except (ValueError, RecursionError):
              skip("invalid merged PR response JSON")
              raise SystemExit(0)
          if (not isinstance(pages, list)
                  or any(not isinstance(page, list) for page in pages)
                  or any(not isinstance(pr, dict) for page in pages for pr in page)):
              skip("invalid merged PR response page array")
              raise SystemExit(0)
          # An answer with no page at all is an anomaly, never an empty result:
          # it fails the run at once, with no retry and no release exemption.
          if not pages:
              fail("merged PR response has no page")
          matches = [pr for page in pages for pr in page
                     if pr.get("state") == "closed"
                     and pr.get("merged_at") is not None
                     and pr.get("merge_commit_sha") == sha
                     and isinstance(pr.get("base"), dict)
                     and pr["base"].get("ref") == "main"]
          if not matches and not any(pages):
              # A valid empty result alone permits another lookup: one or
              # more pages, every one of them an empty list.
              raise SystemExit(3)
          if len(matches) != 1:
              skip(f"found {len(matches)} merged PRs with merge commit {sha} and base main")
              raise SystemExit(0)
          selected = matches[0]
          number = selected.get("number")
          if type(number) is not int or number <= 0:
              fail("empty or unreadable PR number")
          # The association endpoint returns a summary PR without merged_by.
          # Read that selected PR's full API response, binding it to the same
          # merge, base and head before using any identity or merge metadata.
          try:
              response = subprocess.run(
                  ["gh", "api", f"repos/{os.environ['REPO']}/pulls/{number}"],
                  check=True, capture_output=True, text=True)
              pr = json.loads(response.stdout, parse_constant=reject_constant)
          except (subprocess.CalledProcessError, OSError, ValueError, RecursionError):
              fail("unreadable resolved PR response")
          if (not isinstance(pr, dict) or type(pr.get("number")) is not int
                  or pr.get("number") != number
                  or pr.get("state") != "closed" or pr.get("merged") is not True
                  or pr.get("merge_commit_sha") != sha
                  or field(pr, "base", "ref") != "main"
                  or field(pr, "head", "sha") != field(selected, "head", "sha")
                  or field(pr, "merged_at") != field(selected, "merged_at")):
              fail("resolved PR no longer matches the pushed merge")
          head_sha = field(pr, "head", "sha")
          if not re.fullmatch(r"[0-9a-f]{40}", head_sha):
              fail("empty or unreadable PR head SHA")
          head = pr.get("head")
          repo = head.get("repo") if isinstance(head, dict) else None
          fork = repo.get("fork") if isinstance(repo, dict) else None
          if type(fork) is not bool:
              fail("empty or unreadable PR field: head.repo.fork")
          values = {
              "merge_sha": sha,
              "head_sha": head_sha,
              "pr_number": number,
              "pr_url": field(pr, "html_url"),
              "merged_at": field(pr, "merged_at"),
              "head_repo": field(pr, "head", "repo", "full_name"),
              "head_is_fork": str(fork).lower(),
              "association": field(pr, "author_association"),
              "pr_author": field(pr, "user", "login"),
              "merged_by": field(pr, "merged_by", "login"),
              "ok": "true",
          }
          with open(os.environ["GITHUB_OUTPUT"], "a", encoding="utf-8") as output:
              for key, value in values.items():
                  output.write(f"{key}={value}\n")
          PY
            if [ "$lookup_status" -eq 0 ]; then
              exit 0
            fi
            [ "$lookup_status" -eq 3 ] || exit "$lookup_status"
            if [ "$attempt" -lt 3 ]; then
              echo "::notice::No merged PR found for $SHA (attempt $attempt/3); retrying in 20 seconds"
              sleep 20
            fi
          done
          # A release commit has no pull request: release.yml pushes it with the
          # release App's token, one commit per push. Only that push actor,
          # pushing one commit whose every changed path is in
          # RELEASE_COMMIT_PATHS, skips here; anything else is refused below.
          RELEASE_PUSH_ACTOR='pineforge-app[bot]'
          release_status=1
          if [ "$PUSH_ACTOR" = "$RELEASE_PUSH_ACTOR" ]; then
            # Every page of the pushed commit's file list; a failed read refuses.
            if commit=$(gh api --paginate --slurp "repos/$REPO/commits/$SHA?per_page=100"); then
              release_status=0
              python3 - 3<<<"$commit" <<'RELEASE_PY' || release_status=$?
          import json
          import os
          import re

          # The only paths the engine's release commit changes: its release.yml
          # commits the first two, and a root-level CHANGELOG* is the third.
          ENGINE_RELEASE_PATHS = re.compile(
              r"VERSION|docker/run_failure_codes_diff\.json|CHANGELOG[^/]*")
          # The only path the code generator's release commit changes: its
          # release.yml commits VERSION alone.
          CODEGEN_RELEASE_PATHS = re.compile(r"VERSION")
          # One set per repository, never the union of the two. The axis rule is
          # the "Determine repo axis" step's: a repository name containing
          # `codegen` is the codegen axis, any other is the engine axis.
          RELEASE_COMMIT_PATHS = (
              CODEGEN_RELEASE_PATHS if "codegen" in os.environ["REPO"]
              else ENGINE_RELEASE_PATHS)
          # The commit API lists at most 3000 file records: a list that long may
          # be cut. The limit counts records, never the path names they carry.
          FILE_LIST_LIMIT = 3000

          def reject_constant(value):
              raise ValueError(f"invalid JSON constant: {value}")

          # A release is one commit, so its first parent is the commit main
          # held before the push. A push event without that commit refuses.
          before = os.environ.get("BEFORE", "")
          if not re.fullmatch(r"[0-9a-f]{40}", before):
              raise SystemExit(1)
          try:
              with open(3, encoding="utf-8") as stream:
                  pages = json.load(stream, parse_constant=reject_constant)
          except (OSError, ValueError, RecursionError):
              raise SystemExit(1)
          if not isinstance(pages, list) or not pages:
              raise SystemExit(1)
          records = 0
          paths = []
          for page in pages:
              files = page.get("files") if isinstance(page, dict) else None
              if not isinstance(files, list) or page.get("sha") != os.environ["SHA"]:
                  raise SystemExit(1)
              # An absent or unreadable first parent refuses, as does any
              # parent other than the commit before the push: more than one
              # commit was pushed, and only the last one is listed here.
              parents = page.get("parents")
              first = parents[0] if isinstance(parents, list) and parents else None
              parent = first.get("sha") if isinstance(first, dict) else None
              if not isinstance(parent, str) or parent != before:
                  raise SystemExit(1)
              records += len(files)
              for changed in files:
                  if not isinstance(changed, dict):
                      raise SystemExit(1)
                  paths.append(changed.get("filename"))
                  if changed.get("status") == "renamed" or "previous_filename" in changed:
                      # A rename also changes the path it leaves. A renamed
                      # record that does not name that path refuses the read.
                      previous = changed.get("previous_filename")
                      if not isinstance(previous, str):
                          raise SystemExit(1)
                      paths.append(previous)
          if (not paths or records >= FILE_LIST_LIMIT
                  or not all(isinstance(path, str) and RELEASE_COMMIT_PATHS.fullmatch(path)
                             for path in paths)):
              raise SystemExit(1)
          RELEASE_PY
            fi
          fi
          if [ "$release_status" -eq 0 ]; then
            echo "ok=false" >> "$GITHUB_OUTPUT"
            echo "release commit: baseline is recorded by the release_tag route, not post-merge promote"
            exit 0
          fi
          echo "ok=false" >> "$GITHUB_OUTPUT"
          echo "::error title=baseline-promotion::DEFERRED_NOT_FOUND: no merged PR found for $SHA after 3 attempts; baseline unchanged"
          echo "baseline promotion: DEFERRED_NOT_FOUND: no merged PR found for $SHA after 3 attempts; baseline unchanged" >> "$GITHUB_STEP_SUMMARY"
          exit 1

      - name: Only our own merged pull requests and dispatches promote the baseline
        id: authorize
        if: steps.pr.outputs.ok == 'true'
        env:
          EVENT: ${{ github.event_name }}
          REPO: ${{ github.repository }}
          HEAD_REPO: ${{ steps.pr.outputs.head_repo }}
          HEAD_IS_FORK: ${{ steps.pr.outputs.head_is_fork }}
          ASSOCIATION: ${{ steps.pr.outputs.association }}
          PR_AUTHOR: ${{ steps.pr.outputs.pr_author }}
          MERGED_BY: ${{ steps.pr.outputs.merged_by }}
          GH_TOKEN: ${{ github.token }}   # read-only use: permission lookups for the PR author and merger
          # Bot logins whose same-repository pull requests count as ours: dependabot[bot] (CI-DEPBOT A)
          # and the org's own GitHub App bot logins by name (space-separated), nothing else.
          ALLOWED_BOTS: "dependabot[bot] pineforge-app[bot]"
        run: |
          set -euo pipefail
          fail() { echo "::error title=authz::$1"; echo "authz: REFUSED: $1" >> "$GITHUB_STEP_SUMMARY"; exit 1; }
          case "$EVENT" in
            workflow_dispatch)
              # Only someone with write access to this repository (or our App's token) can cause these
              # events; none of them runs pull-request code.
              ;;
            push)
              [ -n "$REPO" ] || fail "repository is empty"
              [ "$HEAD_REPO" = "$REPO" ] || fail "pull request from another repository (${HEAD_REPO:-unknown})"
              [ "$HEAD_IS_FORK" = "false" ] || fail "pull request from a fork"
              [ -n "$ASSOCIATION" ] || fail "pull request author association is empty"
              [ -n "$PR_AUTHOR" ] || fail "pull request author is empty"
              case "$ASSOCIATION" in
                OWNER|MEMBER|COLLABORATOR) ;;
                *)
                  case " $ALLOWED_BOTS " in
                    *" $PR_AUTHOR "*) ;;
                    *)
                      # A member whose org membership is private shows as CONTRIBUTOR: ask GitHub for the
                      # author's permission on this repository; anything but admin/maintain/write (or a
                      # failed call) refuses.
                      perm=$(gh api "repos/$REPO/collaborators/$PR_AUTHOR/permission" --jq .permission 2>/dev/null || echo none)
                      case "$perm" in admin|maintain|write) ;; *) fail "author ${PR_AUTHOR:-unknown} (${ASSOCIATION:-NONE}) has permission '$perm', not write, and is not an allowlisted bot" ;; esac ;;
                  esac ;;
              esac
              [ -n "$MERGED_BY" ] || fail "push merger is empty"
              case " $ALLOWED_BOTS " in
                *" $MERGED_BY "*) ;;
                *)
                  # No author_association exists for the merger: ask GitHub for the merger's permission on
                  # this repository; anything but admin/maintain/write (or a failed call) refuses.
                  perm=$(gh api "repos/$REPO/collaborators/$MERGED_BY/permission" --jq .permission 2>/dev/null || echo none)
                  case "$perm" in admin|maintain|write) ;; *) fail "push merger ${MERGED_BY:-unknown} has permission '$perm', not write" ;; esac ;;
              esac ;;
            *) fail "event $EVENT does not run baseline promotion (only push and workflow_dispatch are allowed)" ;;
          esac
          echo "authz: allowed ($EVENT${PR_AUTHOR:+ by $PR_AUTHOR})" >> "$GITHUB_STEP_SUMMARY"
          echo "ok=true" >> "$GITHUB_OUTPUT"

'''
PROMOTE_IF = ("${{ needs.promote-guard.result == 'success' && "
              "needs.promote-guard.outputs.ok == 'true' }}")
GATE_NEEDS = 'needs: [authz, changes, preflight, build, corpus-parity-subset]'
POST_GATE_NEEDS = ('needs: [authz, changes, preflight, build-x86-gcc133, smoke, smoke-arm, sanitizers, '
                   'corpus-parity-subset]')
# The matrix dependency already aggregates the selected cells. Its result must
# never be excused for the PR-only exclusion: no job was created for that cell.
# Pin the whole step so a widened passed(), a later override or a missing-result
# fallback cannot keep the required snippets while accepting a failed proof.
GATE_STEP = r'''      - name: Require every verification job to have passed
        shell: bash
        env:
          AUTHZ_RESULT: ${{ needs.authz.result }}
          CHANGES_RESULT: ${{ needs.changes.result }}
          DOCS_ONLY: ${{ needs.changes.outputs.docs_only }}
          GITHUB_ONLY: ${{ steps.github-only.outputs.github_only }}
          PREFLIGHT_RESULT: ${{ needs.preflight.result }}
          BUILD_RESULT: ${{ needs.build.result }}
          PARITY_RESULT: ${{ needs.corpus-parity-subset.result }}
        run: |
          printf '%s\n' "authz: $AUTHZ_RESULT" "changes: $CHANGES_RESULT, docs only: ${DOCS_ONLY:-unanswered}" \
            "preflight: $PREFLIGHT_RESULT" "matrix: $BUILD_RESULT" \
            "corpus parity (subset): $PARITY_RESULT"
          # Every selected PR proof must pass.
          # GitHub-only skips use this job's own API read, never changes' output.
          # Classified docs-only skips retain their policy; preflight must pass.
          docs_only=false
          if [[ "$CHANGES_RESULT" == "success" && "$DOCS_ONLY" == "true" ]]; then docs_only=true; fi
          github_only=false
          if [[ "$GITHUB_EVENT_NAME" == "pull_request" && "${GITHUB_ONLY:-false}" == "true" ]]; then github_only=true; fi
          passed() { [[ "$1" == "success" || ( ( "$docs_only" == "true" || "$github_only" == "true" ) && "$1" == "skipped" ) ]]; }
          [[ "$AUTHZ_RESULT" == "success" && "$CHANGES_RESULT" == "success" ]] \
            && [[ "$PREFLIGHT_RESULT" == "success" ]] && passed "$BUILD_RESULT" \
            && passed "$PARITY_RESULT"
'''
POST_GATE_STEP = r'''      - name: Require every verification job to have passed
        shell: bash
        env:
          AUTHZ_RESULT: ${{ needs.authz.result }}
          CHANGES_RESULT: ${{ needs.changes.result }}
          DOCS_ONLY: ${{ needs.changes.outputs.docs_only }}
          PREFLIGHT_RESULT: ${{ needs.preflight.result }}
          X86_GCC133_RESULT: ${{ needs.build-x86-gcc133.result }}
          SMOKE_RESULT: ${{ needs.smoke.result }}
          ARM_SMOKE_RESULT: ${{ needs.smoke-arm.result }}
          SANITIZER_RESULT: ${{ needs.sanitizers.result }}
          PARITY_RESULT: ${{ needs.corpus-parity-subset.result }}
        run: |
          printf '%s\n' "authz: $AUTHZ_RESULT" "changes: $CHANGES_RESULT, docs only: ${DOCS_ONLY:-unanswered}" \
            "preflight: $PREFLIGHT_RESULT" "native x86 GNU 13.3.0: $X86_GCC133_RESULT" \
            "amd64 smoke: $SMOKE_RESULT" "arm64 smoke: $ARM_SMOKE_RESULT" \
            "sanitizers: $SANITIZER_RESULT" "corpus parity (subset): $PARITY_RESULT"
          # Every smoke leg and the subset parity must pass. Only a classified
          # docs-only push may skip them; preflight passes even for a docs-only push.
          docs_only=false
          if [[ "$CHANGES_RESULT" == "success" && "$DOCS_ONLY" == "true" ]]; then docs_only=true; fi
          passed() { [[ "$1" == "success" || ( "$docs_only" == "true" && "$1" == "skipped" ) ]]; }
          [[ "$AUTHZ_RESULT" == "success" && "$CHANGES_RESULT" == "success" ]] \
            && [[ "$PREFLIGHT_RESULT" == "success" ]] \
            && [[ "$X86_GCC133_RESULT" == "success" ]] \
            && passed "$SMOKE_RESULT" && passed "$ARM_SMOKE_RESULT" \
            && passed "$SANITIZER_RESULT" && passed "$PARITY_RESULT"
'''
# No stage of this preflight carries a timeout: the verifier self-tests
# (test_ci_verify.py) drive the real literal-aware parity, receipt and
# submodule guards across parallel unittest shards (ci_run_unittest_shards.py),
# and no bound of this file's may fail a run for slowness (owner rule,
# 2026-10-12). A stage that hangs is caught only by the job's own platform
# maximum, 360 minutes.
# A job's header -- any id GitHub accepts -- and the top-level jobs and on keys.
_JOB_HEADER = re.compile(r'^  ([A-Za-z_][A-Za-z0-9_-]*):[ \t]*(?:#.*)?$', re.MULTILINE)
_JOBS_KEY = re.compile(r'^jobs:[ \t]*(?:#.*)?$', re.MULTILINE)
_ON_KEY = re.compile(r'^(?:on|"on"|\'on\')[ \t]*:[ \t]*([^#\n]*)', re.MULTILINE)
# --jobs and every abbreviation argparse accepts for it in ci_verify.py, and a
# call of ci_verify itself, as a script or a module.
_JOBS_FLAG = re.compile(r'(?<![\w-])--j(?:o|ob|obs)?(?=[\s=]|$)')
_VERIFY_CALL = re.compile(r'\bci_verify\.py\b|-m\s+ci_verify\b')
_NATIVE_X86_CALL = re.compile(r'\bci_native_x86_release\.py\b')
_LITERAL_CACHE_HASH = re.compile(
    r'''\$\{\{\s*hashFiles\(\s*(?:'[^'\n]*'|"[^"\n]*")'''
    r'''(?:\s*,\s*(?:'[^'\n]*'|"[^"\n]*"))*\s*\)\s*\}\}-''')
_STATUS_FUNCTION = re.compile(r'\b(?:always|cancelled|failure|success)\s*\(', re.IGNORECASE)


def _jobs_text(workflow: str) -> str | None:
    """The jobs mapping: from the jobs key to the next top-level key."""
    key = _JOBS_KEY.search(workflow)
    if not key:
        return None
    text = workflow[key.end():]
    after = re.search(r'^[^\s#]', text, re.MULTILINE)
    return text[:after.start()] if after else text


def _jobs(workflow: str) -> dict[str, str]:
    text = _jobs_text(workflow) or ''
    matches = list(_JOB_HEADER.finditer(text))
    return {match.group(1): text[match.end():
                                 matches[index + 1].start() if index + 1 < len(matches)
                                 else len(text)]
            for index, match in enumerate(matches)}


def _code(text: str) -> list[str]:
    return [line for line in text.split('\n')
            if line.strip() and not line.lstrip().startswith('#')]


def _indent(line: str) -> int:
    return len(line) - len(line.lstrip(' '))


def _unparsed(workflow: str) -> list[str]:
    """Lines of the jobs mapping no job header accounts for: the parse fails closed."""
    text = _jobs_text(workflow)
    if text is None:
        return ['jobs:']
    first = _JOB_HEADER.search(text)
    stray = _code(text[:first.start()] if first else text)
    for body in _jobs(workflow).values():
        stray += [line for line in _code(body) if _indent(line) <= 2]
    return stray


def _key_value(line: str, key: str) -> str | None:
    """The value after `key:` on this line, the key bare or quoted; else None."""
    match = re.match(r'(["\']?)' + re.escape(key) + r'\1[ \t]*:(?:[ \t]+(.*)|$)', line.strip())
    if match is None:
        return None
    value = match.group(2) or ''
    return '' if value.startswith('#') else value


ACTION_PIN_SHA = re.compile(r'\A[^@\s]+@[0-9a-f]{40}\Z')
ACTION_PIN_COMMENT = re.compile(
    r'\A#[ \t]+v[0-9]+(?:\.[0-9]+)*'
    r'(?:-[0-9A-Za-z]+(?:[.-][0-9A-Za-z]+)*)?'
    r'(?:\+[0-9A-Za-z]+(?:[.-][0-9A-Za-z]+)*)?[ \t]*\Z')
ACTION_PIN_EXEMPT_PREFIXES = ('./', 'docker://')
# This is a whitelist for our reviewed workflow files, not a YAML parser.
# Only plain block keys, scalar values, block scalars and scalar sequences
# are supported; literal {} / [] are allowed as a whole plain-key value.
_ACTION_YAML_KEY = re.compile(r'([A-Za-z_][A-Za-z0-9_-]*) *:(?: +(.*)|$)')
_ACTION_YAML_QUOTED = re.compile(r'"(?:\\.|[^"\\])*"' r"|'(?:''|[^'])*'")
_ACTION_BLOCK_SCALAR = re.compile(r'[|>](?:[+-][1-9]?|[1-9][+-]?)?')
_ACTION_EMPTY_COLLECTION = re.compile(r'\{[ \t]*\}|\[[ \t]*\]')
_ACTION_YAML_FORBIDDEN_CHARACTER = re.compile(
    r'\r(?!\n)|[\x00-\x08\x0b\x0c\x0e-\x1f\x85\u2028\u2029]')
_ACTION_YAML_PROPERTIES = {'&': 'anchors', '*': 'aliases', '!': 'tags',
                          '?': 'explicit keys', ':': 'explicit keys'}


def _action_yaml_visible(value: str, *,
                         sequence: list[str] | None = None) -> tuple[str, str, list[str]]:
    """Return code, masked code, quoted tokens; expressions/comments are opaque."""
    visible, quoted, index = [], [], 0
    depth = len(sequence) if sequence else 0
    flow = bool(depth) or value.startswith('[')
    element_start = bool(sequence and sequence[-1] in ('empty', 'comma'))
    while index < len(value):
        char = value[index]
        if char == '#' and (index == 0 or value[index - 1] == ' '):
            return value[:index].rstrip(' '), ''.join(visible), quoted
        if value.startswith('${{', index):
            end, in_string = index + 3, False
            # Every iteration advances; doubled quotes cannot be repartitioned
            # into adjacent strings when an expression has no closing }}.
            while end < len(value):
                if value[end] == "'":
                    if in_string and value.startswith("''", end):
                        end += 2
                        continue
                    in_string = not in_string
                elif not in_string and value.startswith('}}', end):
                    end += 2
                    break
                end += 1
            else:
                visible.append(value[index:])
                break
            token = value[index:end]
        elif char in ('"', "'") and (not flow or depth and element_start):
            end = index + 1
            while end < len(value):
                if char == '"' and value[end] == '\\':
                    end += 2
                    continue
                if value[end] == char:
                    if char == "'" and value.startswith("''", end):
                        end += 2
                        continue
                    end += 1
                    break
                end += 1
            else:
                # Keep the opening quote visible so the grammar refuses it.
                visible.append(value[index:])
                break
            token = value[index:end]
            quoted.append(token)
        else:
            visible.append(char)
            if flow:
                if char == '[':
                    depth += 1
                    element_start = True
                elif char == ']':
                    depth = max(0, depth - 1)
                    element_start = False
                elif char == ',':
                    element_start = True
                elif char != ' ':
                    # An embedded quote remains data, never a masking token.
                    element_start = False
            index += 1
            continue
        # Retain positions and a nonblank scalar placeholder, including for "".
        visible.append('v' + ' ' * (len(token) - 1))
        element_start = False
        index = end
    return value.rstrip(' '), ''.join(visible), quoted


def _action_yaml_value(value: str, *, whole_key: bool, sequence: list[str]) -> str | None:
    """Accept a scalar or scalar flow sequence; return a construct to refuse."""
    code, visible, quoted = _action_yaml_visible(value, sequence=sequence)
    if not code:
        return None
    if not sequence:
        if code[0] in _ACTION_YAML_PROPERTIES:
            return _ACTION_YAML_PROPERTIES[code[0]]
        if whole_key and _ACTION_EMPTY_COLLECTION.fullmatch(code):
            return None
        if code.startswith('{'):
            return 'flow mappings'
        if code.startswith(('"', "'")):
            if not _ACTION_YAML_QUOTED.fullmatch(code):
                return 'quoted scalars'
            return 'quoted escapes' if '\\' in code else None
        if _ACTION_BLOCK_SCALAR.fullmatch(code):
            return None
        if not code.startswith('['):
            # Quotes embedded in a plain scalar are data (e.g. shell printf),
            # while a colon separator would introduce another mapping key.
            if re.search(r':(?:[ \t]|$)', visible):
                return 'inline mapping keys'
            if code[0] in ']}|>%@`,' or re.match(r'-(?:[ \t]|$)', code):
                return 'block structure'
            return 'expressions' if '${{' in visible else None
    # Flow sequences may span lines, but their items must remain scalars or
    # nonempty sequences: even an implicit mapping without braces is refused.
    if re.search(r'[{}]|:(?=[ \t,\]}]|$)', visible):
        return 'flow mappings'
    property_token = re.search(r'(?:^|[ \t,\[])([&*!?:])', visible)
    if property_token:
        return _ACTION_YAML_PROPERTIES[property_token.group(1)]
    if any('\\' in token for token in quoted):
        return 'quoted escapes'
    if re.search(r'''["']''', visible):
        return 'quoted scalars'
    if '${{' in visible:
        return 'expressions'
    closed = False
    for char in visible:
        if char in ' \t':
            continue
        if closed:
            return 'flow sequences'
        if char == '[':
            if sequence:
                if sequence[-1] in ('value', 'closed'):
                    return 'flow sequences'
                sequence[-1] = 'value'
            sequence.append('empty')
        elif char == ']':
            if not sequence:
                return 'flow sequences'
            if sequence.pop() == 'empty':
                return 'empty collections'
            if sequence:
                sequence[-1] = 'closed'
            else:
                closed = True
        elif char == ',':
            if not sequence or sequence[-1] not in ('value', 'closed'):
                return 'flow sequences'
            sequence[-1] = 'comma'
        else:
            if not sequence or sequence[-1] == 'closed':
                return 'flow sequences'
            if sequence[-1] != 'value' and char in '|>%@`':
                return 'flow sequences'
            sequence[-1] = 'value'
    return None


def action_uses(sources: dict[str, str], *,
                findings: list[str]) -> Iterator[tuple[str, int, str, str]]:
    """Whitelist workflow YAML, then yield plain block uses scalars for pinning."""
    for name, text in sources.items():
        # Refuse the raw file before any scalar-body, comment or flow skip.
        # LF and CRLF are the only supported line endings, including in data.
        offense = _ACTION_YAML_FORBIDDEN_CHARACTER.search(text)
        if offense is not None:
            char = offense.group()
            number = text.count('\n', 0, offense.start()) + 1
            source_line = text.replace('\r\n', '\n').split('\n')[number - 1].strip(' \t')
            construct = ('unsupported line break' if char in '\r\x85\u2028\u2029\v\f'
                         else 'unsupported control character')
            findings.append(
                f'{name}:{number}: unsupported YAML construct in a workflow '
                f'({construct} U+{ord(char):04X}): '
                f'rewrite it in plain block style; {source_line!r}')
            continue
        scalar_depth = None
        sequence = []
        sequence_start = None
        refused_flow_depth = 0
        refused_flow_indent = 0
        for number, line in enumerate(text.replace('\r\n', '\n').split('\n'), 1):
            if scalar_depth is not None:
                if not line.strip(' ') or _indent(line) > scalar_depth:
                    continue
                scalar_depth = None
            unsupported_whitespace = any(
                char == '\ufeff' or char not in ' \t' and
                unicodedata.category(char) in {'Zs', 'Zl', 'Zp', 'Cc'}
                for char in line)
            if not unsupported_whitespace and (
                    not line.strip(' ') or line.lstrip(' ').startswith('#')):
                continue
            if refused_flow_depth:
                if _indent(line) <= refused_flow_indent:
                    refused_flow_depth = 0
                    # An aligned closing tail belongs to the refused flow;
                    # any other outdent is scanned again as a block line.
                    if line.lstrip(' ').startswith(('}', ']')):
                        continue
                else:
                    # This collection is already refused. Quotes are plain
                    # text here: they must never mask a closing delimiter.
                    for char in line:
                        if char in '{[':
                            refused_flow_depth += 1
                        elif char in '}]':
                            refused_flow_depth -= 1
                        if not refused_flow_depth:
                            break
                    continue
            stripped = line.strip(' ')
            step = re.match(r'-[ \t]+', stripped)
            key_line = stripped[step.end():] if step and not sequence else stripped
            key = _ACTION_YAML_KEY.fullmatch(key_line) if not sequence else None
            first = (key.group(2) or '').strip(' ') if key else None
            node = first if first is not None else key_line
            code, visible, _ = _action_yaml_visible(node, sequence=sequence)
            sequence_depth = len(sequence)
            # Recover only the extent of a refused property-prefixed block,
            # so an anchored script produces its anchor finding, not script
            # uses findings. This never authorizes the property itself.
            recovery = re.sub(r'^(?:[&*!][^ \t]+[ \t]*)+', '', code)
            if not sequence and _ACTION_BLOCK_SCALAR.fullmatch(recovery):
                # A bare "- |" owns its body from the dash column; "- run: |"
                # owns it from the mapping key's column after the dash.
                scalar_depth = _indent(line) + (step.end() if step and key else 0)
            quoted_key = _ACTION_YAML_QUOTED.match(key_line)
            if unsupported_whitespace:
                unsupported = 'unsupported whitespace'
            elif '\t' in re.match(r'[ \t]*', line).group() or (
                    step and '\t' in step.group()):
                unsupported = 'tab indentation'
            elif re.match(r'(?:---|\.\.\.)(?:[ \t]|$)', stripped):
                unsupported = 'document markers'
            elif not sequence and quoted_key and key_line[quoted_key.end():].lstrip(' ').startswith(':'):
                unsupported = 'quoted keys'
            elif not sequence and re.match(r'<<[ \t]*:', key_line):
                unsupported = 'merge keys'
            elif not sequence and not key and not step:
                unsupported = (_ACTION_YAML_PROPERTIES.get(key_line[0])
                               or 'block structure')
            else:
                unsupported = _action_yaml_value(node, whole_key=key is not None,
                                                 sequence=sequence)
                if key and key.group(1) == 'permissions' and code.startswith('{'):
                    parts = _admit_flow_parts(code)
                    if parts is not None and all(re.fullmatch(
                            r'[A-Za-z0-9_.-]+[ \t]*:[ \t]*[A-Za-z0-9_.-]+', part)
                            for part in parts):
                        unsupported = None
                if unsupported is None and key and key.group(1) == 'uses' and (
                        not code or _ACTION_BLOCK_SCALAR.fullmatch(code)
                        or code.startswith(('{', '['))):
                    unsupported = 'uses keys'
            if sequence and not sequence_depth:
                sequence_start = number, line
            if unsupported is not None:
                # The finding refuses the entire unsupported collection;
                # its inner mapping lines cannot become accepted block keys.
                if sequence_depth or recovery.startswith(('{', '[')):
                    refused_flow_depth = max(0, sequence_depth
                                             + sum(1 if char in '{[' else -1
                                                   for char in visible if char in '{}[]'))
                    refused_flow_indent = _indent(sequence_start[1] if sequence_depth else line)
                sequence.clear()
                source_line = line.strip(' \t')
                findings.append(
                    f'{name}:{number}: unsupported YAML construct in a workflow ({unsupported}): '
                    f'rewrite it in plain block style; {source_line!r}')
                continue
            if not key or key.group(1) != 'uses':
                continue
            # Keep quotes separate from the trailing comment: a # inside a
            # quoted scalar is part of the reference, not a version comment.
            scalar = re.fullmatch(
                r"""(?:"([^"]*)"|'([^']*)'|([^\s'"#]+))(?:[ \t]+(#[^\r\n]*))?[ \t]*""",
                first)
            reference = (next(group for group in scalar.groups()[:3] if group is not None)
                         if scalar else first)
            comment = (scalar.group(4) or '') if scalar else ''
            yield name, number, reference, comment
        if sequence:
            number, line = sequence_start
            source_line = line.strip(' \t')
            findings.append(
                f'{name}:{number}: unsupported YAML construct in a workflow (flow sequences): '
                f'rewrite it in plain block style; {source_line!r}')


def action_pin_findings(sources: dict[str, str]) -> list[str]:
    """Refuse YAML outside the supported subset and check every uses scalar."""
    findings = []
    for name, number, reference, comment in action_uses(sources, findings=findings):
        if reference.startswith(ACTION_PIN_EXEMPT_PREFIXES):
            continue
        if ACTION_PIN_SHA.fullmatch(reference) and ACTION_PIN_COMMENT.fullmatch(comment):
            continue
        findings.append(
            f'{name}:{number}: third-party uses {reference!r} must be pinned to a '
            '40-character lowercase hex SHA with a trailing # v<version> comment')
    return findings


def _admit_strip_comment(value: str) -> str:
    """Strip a YAML comment without opening quoted or expression text."""
    quote = None
    index = 0
    while index < len(value):
        if value.startswith('${{', index) and quote is None:
            end = value.find('}}', index + 3)
            if end < 0:
                return value.rstrip()
            index = end + 2
            continue
        char = value[index]
        if quote:
            if quote == '"' and char == '\\':
                index += 2
                continue
            if char == quote:
                quote = None
        elif char in ('"', "'"):
            quote = char
        elif char == '#' and (index == 0 or value[index - 1].isspace()):
            return value[:index].rstrip()
        index += 1
    return value.rstrip()


def _admit_flow_parts(value: str) -> list[str] | None:
    """Split one complete flow collection, retaining quoted scalar contents."""
    value = _admit_strip_comment(value).strip()
    if len(value) < 2 or value[0] not in '[{' or value[-1] != {'[': ']', '{': '}'}[value[0]]:
        return None
    inner = value[1:-1].strip()
    if not inner:
        return []
    parts, start, quote, depth = [], 0, None, 0
    index = 0
    while index < len(inner):
        char = inner[index]
        if quote:
            if quote == '"' and char == '\\':
                return None
            if char == quote:
                quote = None
        elif char in ('"', "'"):
            quote = char
        elif char in '[{':
            depth += 1
        elif char in ']}':
            if depth == 0:
                return None
            depth -= 1
        elif char == ',' and depth == 0:
            parts.append(inner[start:index].strip())
            start = index + 1
        index += 1
    if quote or depth:
        return None
    parts.append(inner[start:].strip())
    return parts


def _admit_scalar(value: str) -> bool:
    """Whether a flow item is one plain or unescaped quoted scalar."""
    if re.fullmatch(r'[A-Za-z0-9_.-]+', value):
        return True
    if re.fullmatch(r'"[^"\\]*"|\'[^\']*\'', value):
        return True
    return False


def _admit_flow_findings(name: str, key: str, value: str, line: int, *,
                         native_matrix: bool = False) -> list[str]:
    """Apply the deliberately small flow grammar to routing and capability keys."""
    value = _admit_strip_comment(value).strip()
    if not value or value.startswith('${{'):
        if key == 'runs-on' and value.startswith('${{') and not (
                Path(name).name == 'release.yml' and value == '${{ matrix.runner }}'
                or native_matrix and value == GKE_MATRIX_RUNNER):
            return [f'{name}:{line}: every runs-on must be a literal value']
        return []
    if key == 'permissions':
        if not value.startswith(('{', '[')):
            return []
        parts = _admit_flow_parts(value)
        if parts is None or value[0] != '{':
            return [f'{name}:{line}: permissions flow value is not a plain mapping']
        seen = set()
        for part in parts:
            match = re.fullmatch(r'([A-Za-z0-9_.-]+)[ \t]*:[ \t]*([A-Za-z0-9_.-]+)', part)
            if not match or match.group(1) in seen:
                return [f'{name}:{line}: permissions flow mapping must contain unique plain scalars']
            seen.add(match.group(1))
        return []
    if key == 'runs-on':
        if value.startswith('['):
            parts = _admit_flow_parts(value)
            if parts is None or not parts or any(not _admit_scalar(part) for part in parts):
                return [f'{name}:{line}: runs-on flow value must be a one-level scalar sequence']
            return []
        if value.startswith(('{', '${{')) or value.startswith(('*', '&', '!')):
            return [f'{name}:{line}: runs-on must not use a flow mapping, expression, alias, anchor or tag']
        return []
    if key in ('uses', 'secrets', 'environment', 'container') and value.startswith(('[', '{')):
        return [f'{name}:{line}: {key} must not use a flow value']
    return []


def admit_yaml_findings(sources: dict[str, str]) -> list[str]:
    """Refuse parser differentials in structural YAML positions."""
    findings = []
    for name, text in sources.items():
        native_matrix = (Path(name).name == 'native-live.yml'
                         and _native_runner_matrix('native-live.yml', 'native-live',
                                                   _jobs(text).get('native-live', '')))
        mac_matrix = (Path(name).name == MAC_PARITY_WORKFLOW
                      and _job_block(_jobs(text).get('play', ''), 'strategy') == _code(MAC_PARITY_STRATEGY))
        stack: list[tuple[int, str]] = []
        seen: set[tuple[tuple[str, ...], str]] = set()
        block_indent: int | None = None
        lines = text.replace('\r\n', '\n').split('\n')
        for number, raw in enumerate(lines, 1):
            if '\r' in raw:
                findings.append(f'{name}:{number}: bare CR is not valid workflow YAML')
            if any(char == '\ufeff' or char in '\u0085\u2028\u2029'
                   or '\u202a' <= char <= '\u202e'
                   or '\u2066' <= char <= '\u2069'
                   or (ord(char) < 0x20 and char not in '\t\r\n')
                   for char in raw):
                findings.append(f'{name}:{number}: unsupported control or directional character')
            leading = re.match(r'[ \t]*', raw).group()
            if '\t' in leading or re.match(r'-\t', raw.lstrip(' ')):
                findings.append(f'{name}:{number}: tab indentation is refused')
            indent = len(leading.replace('\t', '    '))
            stripped = raw[len(leading):]
            if block_indent is not None:
                if stripped and indent <= block_indent:
                    block_indent = None
                else:
                    continue
            if not stripped or stripped.startswith('#'):
                continue
            if re.match(r'(?:---|\.\.\.)(?:[ \t]|$)', stripped):
                findings.append(f'{name}:{number}: YAML document markers are refused')
                continue
            if re.match(r'\?', stripped) or re.match(r'-[ \t]+\?', stripped):
                findings.append(f'{name}:{number}: explicit YAML keys are refused')
            if re.match(r'(?:"[^"]*$|\'[^\']*$)', stripped) and ':' not in stripped:
                if number < len(lines) and re.match(r'[ \t]*[^#]*:', lines[number]):
                    findings.append(f'{name}:{number}: keys may not span lines')
            if re.search(r':\s*[|>](?:[+-]|\d)?', stripped):
                block_indent = indent

            key_match = re.match(
                r'(?:-[ \t]+)?(?P<key>"(?:\\.|[^"\\])*"|\'(?:\'\'|[^\'])*\'|'
                r'[A-Za-z_][A-Za-z0-9_-]*)[ \t]*:(?P<value>.*)$', stripped)
            if key_match:
                raw_key = key_match.group('key')
                key = raw_key.strip('"\'')
                value = key_match.group('value')
                if raw_key[:1] in ('"', "'") and '\\' in raw_key:
                    findings.append(f'{name}:{number}: escaped quoted keys are refused')
                if stripped.startswith('- '):
                    while stack and stack[-1][0] >= indent:
                        stack.pop()
                    stack.append((indent, f'@sequence-item:{number}'))
                else:
                    while stack and indent <= stack[-1][0]:
                        stack.pop()
                scope = tuple(item[1] for item in stack)
                marker = (scope, key)
                if marker in seen:
                    findings.append(f'{name}:{number}: duplicate key {key!r} at one mapping level')
                seen.add(marker)
                stack.append((indent, key))
                if key == '<<':
                    findings.append(f'{name}:{number}: merge keys are refused')
                findings.extend(_admit_flow_findings(
                    name, key, value, number,
                    native_matrix=(native_matrix and scope == ('jobs', 'native-live')
                                   or mac_matrix and scope == ('jobs', 'play'))))
                visible = _admit_strip_comment(value).lstrip()
                if visible.startswith(('&', '*', '!')):
                    findings.append(f'{name}:{number}: anchors, aliases and tags are refused')
                continue
            visible = _admit_strip_comment(stripped)
            sequence_value = re.sub(r'^-[ \t]+', '', visible).lstrip()
            if visible.startswith(('&', '*', '!')) or sequence_value.startswith(('&', '*', '!')):
                findings.append(f'{name}:{number}: anchors, aliases and tags are refused')
            flow_context = False
            quote = None
            index = 0
            while index < len(visible):
                if visible.startswith('${{', index) and quote is None:
                    end = visible.find('}}', index + 3)
                    index = len(visible) if end < 0 else end + 2
                    continue
                char = visible[index]
                if quote:
                    if char == quote:
                        quote = None
                elif char in ('"', "'"):
                    quote = char
                elif char in '[{':
                    flow_context = True
                elif char in ']}':
                    flow_context = False
                elif flow_context and char in '&*!':
                    findings.append(f'{name}:{number}: flow anchors, aliases and tags are refused')
                index += 1
        if stack and block_indent is not None:
            block_indent = None
    return list(dict.fromkeys(findings))


def admit_shape_findings(sources: dict[str, str | bytes]) -> list[str]:
    """Apply the finite shape bounds before the text scanner runs."""
    findings = []
    total = 0
    if len(sources) > ADMIT_MAX_FILES:
        findings.append(f'admit: fetched file count {len(sources)} exceeds {ADMIT_MAX_FILES}')
    for name, original in sources.items():
        data = original if isinstance(original, bytes) else original.encode('utf-8')
        total += len(data)
        if len(data) > ADMIT_MAX_FILE_BYTES:
            findings.append(f'{name}: fetched size exceeds {ADMIT_MAX_FILE_BYTES} bytes')
        try:
            text = data.decode('utf-8') if isinstance(original, bytes) else original
        except UnicodeDecodeError:
            findings.append(f'{name}: fetched blob is not valid UTF-8')
            continue
        lines = text.splitlines()
        if len(lines) > ADMIT_MAX_LINES:
            findings.append(f'{name}: line count exceeds {ADMIT_MAX_LINES}')
        scalar_indent: int | None = None
        for number, line in enumerate(lines, 1):
            if len(line) > ADMIT_MAX_LINE:
                findings.append(f'{name}:{number}: line length exceeds {ADMIT_MAX_LINE}')
            leading = len(line) - len(line.lstrip(' '))
            stripped = line.lstrip(' ')
            if scalar_indent is not None:
                if stripped and leading <= scalar_indent:
                    scalar_indent = None
                else:
                    continue
            if re.search(r':\s*[|>](?:[+-]|\d)?', stripped):
                scalar_indent = leading
            if not stripped or stripped.startswith('#'):
                continue
            flow = 0
            quote = None
            for char in stripped:
                if quote:
                    if char == quote:
                        quote = None
                elif char in ('"', "'"):
                    quote = char
                elif char in '[{':
                    flow += 1
                elif char in ']}':
                    flow = max(0, flow - 1)
            depth = leading // 2 + flow
            if depth > ADMIT_MAX_DEPTH:
                findings.append(f'{name}:{number}: structure depth exceeds {ADMIT_MAX_DEPTH}')
    if total > ADMIT_MAX_TOTAL_BYTES:
        findings.append(f'admit: fetched total size exceeds {ADMIT_MAX_TOTAL_BYTES} bytes')
    return list(dict.fromkeys(findings))


def trusted_cache_findings(sources: dict[str, str]) -> list[str]:
    """Trusted workflows and the native curl action have no Actions cache."""
    findings = []
    for source, text in sources.items():
        name = source.removeprefix('.github/workflows/')
        if name not in TRUSTED_CACHE_FILES:
            continue
        if re.search(r'(?m)^\s*(?:-\s+)?uses:\s*actions/cache(?:/(?:restore|save))?@', text):
            findings.append(f'{name}: trusted workflow must not restore or save an Actions cache')
        if re.search(r'(?m)^\s*cache\s*:', text):
            findings.append(f'{name}: trusted workflow must not declare a cache input')
    return findings


def _gke_pr_arm_variant(name: str, jobs: dict[str, str]) -> bool:
    """Select all NEW rules together, only for the defined build-arm job."""
    return name == 'gke-pr.yml' and 'build-arm' in jobs


def _gke_pr_corpus_variant(name: str, jobs: dict[str, str]) -> bool:
    """Select all corpus rules together, only for the defined corpus job."""
    return name == 'gke-pr.yml' and 'corpus-gitlink-result' in jobs


GKE_PR_SMOKE_STEPS = r'''      - name: Checkout the admitted head
        uses: actions/checkout@11d5960a326750d5838078e36cf38b85af677262 # v4.4.0
        with:
          repository: ${{ github.repository }}
          ref: ${{ needs.admit.outputs.head_sha }}
          fetch-depth: 0
          persist-credentials: false
      - name: Set up Python
        uses: actions/setup-python@a26af69be951a213d495a4c3e4e4022e16d87065 # v5.6.0
        with:
          python-version: '3.12'
      - name: Install dependencies
        run: |
          sudo apt-get update
          sudo DEBIAN_FRONTEND=noninteractive apt-get install -y libeigen3-dev tzdata-legacy ccache
      - name: Verify Release
        run: |
          cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
            -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DPINEFORGE_VERSION_SOURCE=FILE \
            -DPython3_EXECUTABLE="$(command -v python3)" -DPINEFORGE_BUILD_TESTS=ON \
            -DPINEFORGE_BUILD_SOURCE_LAYER=ON -DPINEFORGE_BUILD_TUTORIAL=OFF \
            -DPINEFORGE_BUILD_LIVE_RUNNER=OFF -DPINEFORGE_BUILD_CORPUS_STRATEGIES=OFF \
            -DPINEFORGE_BUILD_EXAMPLES=OFF -DPINEFORGE_REQUIRE_ABI_RECEIPTS=OFF \
            -DCMAKE_CXX_COMPILER_LAUNCHER=ccache -DCMAKE_C_COMPILER_LAUNCHER=ccache
          cmake --build build --target pineforge_pr_smoke --parallel "$(getconf _NPROCESSORS_ONLN)"
          ctest --test-dir build -L '^fast$' --output-on-failure --no-tests=error \
            --parallel "$(getconf _NPROCESSORS_ONLN)" --output-junit build/ctest-junit.xml
'''
GKE_PR_SMOKE_OUTPUT_STEP = '''      - name: Retain PR smoke test output
        if: always()
        uses: actions/upload-artifact@ea165f8d65b6e75b540449e92b4886f43607fa02 # v4.6.2
        with:
          name: pr-smoke-${{ github.job }}-${{ github.run_id }}-${{ github.run_attempt }}
          path: |
            build/ctest-junit.xml
            build/Testing/Temporary/LastTest.log
          retention-days: 3
          if-no-files-found: warn
'''
# GitHub cuts a compare list at 300 files. Both readers then take every changed
# path from the trees of the merge base and the head; TRUNCATED is the reader's
# own message. The reader that stopped there is still admitted, so a head cut
# before the trees were read keeps its admission.
GKE_COMPARE_TREES = '''          if len(rows) >= 300:
              # GitHub cuts this list at 300 files: compare the two trees instead.
              def entries(commit):
                  tree = json.loads(subprocess.run(
                      ["gh", "api", f"repos/{os.environ['REPO']}/git/trees/{commit}?recursive=1"],
                      check=True, capture_output=True, text=True).stdout)
                  if tree.get("truncated") is not False:
                      raise SystemExit("TRUNCATED")
                  return {entry["path"]: (entry["mode"], entry["sha"])
                          for entry in tree["tree"] if entry["type"] != "tree"}
              before = entries(response["merge_base_commit"]["sha"])
              after = entries(os.environ["HEAD_SHA"])
              rows = [{"filename": path} for path in sorted(before.keys() | after.keys())
                      if before.get(path) != after.get(path)]
          for row in rows:
'''
GKE_COMPARE_STOP = '''          if len(rows) >= 300:
              raise SystemExit("TRUNCATED")
          for row in rows:
'''


# The corpus is a private repository. Its read key may stand in this one step, which hands it
# to the pinned checkout alone: no step that runs code of a pull request sees it, and the
# checkout takes it away again at its end.
CORPUS_CHECKOUT_STEP = r'''      - name: Check out the private corpus
        uses: actions/checkout@11d5960a326750d5838078e36cf38b85af677262 # v4.4.0
        with:
          repository: pineforge-4pass/pineforge-corpus
          ref: ${{ steps.corpus.outputs.commit }}
          path: corpus
          ssh-key: ${{ secrets.PINEFORGE_CORPUS_READ_KEY }}
          persist-credentials: false
          lfs: true
'''
# On main the caller of corpus-parity.yml hands the key on, by its name.
CORPUS_KEY_CALL = r'''    secrets:
      PINEFORGE_CORPUS_READ_KEY: ${{ secrets.PINEFORGE_CORPUS_READ_KEY }}
'''
CORPUS_KEY_PLACES = {
    'gke-pr.yml': (CORPUS_CHECKOUT_STEP, ('corpus-parity-subset',)),
    'corpus-parity.yml': (CORPUS_CHECKOUT_STEP, ('corpus-parity', 'corpus-parity-subset')),
    MAC_PARITY_WORKFLOW: (CORPUS_CHECKOUT_STEP, ('play',)),
    'ci-post.yml': (CORPUS_KEY_CALL, ('corpus-parity-subset',)),
}


def without_corpus_key(name: str, workflow: str) -> str:
    """The workflow without the one place in each job that may name the corpus's read key.

    The rules on secrets judge all the rest as before. The same key in another job, step or
    spelling, or twice in a job, stays in the text and is refused."""
    allowed, jobs = CORPUS_KEY_PLACES.get(name, ('', ()))
    for job in jobs:
        body = _jobs(workflow).get(job, '')
        if body.count(allowed) == 1:
            workflow = workflow.replace(body, body.replace(allowed, ''), 1)
    return workflow


def gke_admit_workflow_findings(workflow: str, name: str = 'gke-pr.yml') -> list[str]:
    """Rules that bind the hosted admission workflow to the reviewed shape."""
    findings = []
    workflow = without_corpus_key(name, workflow)
    if not workflow:
        return [f'{name}: admission workflow is missing']
    if _events(workflow) != {'pull_request_target'}:
        findings.append(f'{name}: trigger must be exactly pull_request_target')
    if '  branches: [main]' not in workflow:
        findings.append(f'{name}: trigger must restrict branches to main')
    if ('types: [opened, synchronize, reopened, ready_for_review, converted_to_draft]'
            not in workflow):
        findings.append(f'{name}: trigger types are incomplete or reordered')
    run_name = re.compile(
        r'''(?m)^run-name:\s*["']?gke-pr #\$\{\{ github\.event\.pull_request\.number \}\} '''
        r'''\$\{\{ github\.event\.pull_request\.head\.sha \}\}["']?\s*$''')
    if not run_name.search(workflow):
        findings.append(f'{name}: run-name must bind the PR number and head SHA')
    if not re.search(r'(?m)^permissions:\s*\{\s*\}\s*$', workflow):
        findings.append(f'{name}: top-level permissions must be empty')
    # Admission also runs runner_findings, whose _unparsed check refuses quoted job keys.
    jobs = _jobs(workflow)
    arm_variant = _gke_pr_arm_variant(name, jobs)
    corpus_variant = _gke_pr_corpus_variant(name, jobs)
    proofs = PR_ARM_PROOF_JOBS if arm_variant else PR_PROOF_JOBS
    legs_step = GKE_ARM_LEGS_STEP if arm_variant else GKE_LEGS_STEP
    result_template = GKE_ARM_RESULT_STEP if arm_variant else GKE_RESULT_STEP
    required = {'admit', 'preflight', *proofs, NATIVE_X86_JOB, 'legs', 'result'}
    result_needs = ['admit', 'preflight', NATIVE_X86_JOB, 'legs']
    result_dependency = NATIVE_X86_JOB
    if corpus_variant:
        required.add('corpus-gitlink-result')
        result_needs.insert(-1, 'corpus-gitlink-result')
        result_dependency += ', corpus-gitlink-result'
        result_template = GKE_ARM_CORPUS_RESULT_STEP if arm_variant else GKE_CORPUS_RESULT_STEP
    # Today's pair, or the docs-only pair: an x86 if that also skips a docs-only
    # head binds the result step that accepts that skip, and no other pairing.
    x86_if = (NATIVE_X86_PR_DOCS_SKIP_IF
              if _job_values(jobs.get(NATIVE_X86_JOB, ''), 'if') == [NATIVE_X86_PR_DOCS_SKIP_IF]
              else NATIVE_X86_PR_IF)
    if x86_if == NATIVE_X86_PR_DOCS_SKIP_IF:
        result_template = x86_docs_skip_result_step(result_template)
    if not required <= set(jobs):
        findings.append(f'{name}: required jobs are missing')
    if set(jobs) != required:
        findings.append(f'{name} must keep only its admitted PR jobs')
    if _job_block(workflow, 'concurrency') != [
            'concurrency:', '  group: gke-pr-${{ github.event.pull_request.number }}',
            '  cancel-in-progress: true']:
        findings.append(f'{name} must cancel superseded runs for the same PR')
    if _job_values(jobs.get('result', ''), 'if') != ['always()']:
        findings.append(f'{name} result must run always')
    if 'needs.legs.result' not in jobs.get('result', ''):
        findings.append(f'{name} result must test needs.legs.result')
    if _needs(jobs.get('result', '')) != result_needs:
        findings.append(f'{name} result must need admit, preflight, {result_dependency} and legs')
    if 'workflow_call' in workflow or 'uses: ./.github/workflows/' in workflow:
        findings.append(f'{name}: reusable workflow calls are refused')
    if re.search(r'\b(?:secrets\.(?!GITHUB_TOKEN)|id-token\b|environment\s*:)', workflow):
        findings.append(f'{name}: secrets, id-token and environment are refused')
    if re.search(r'actions/cache|^\s*cache\s*:', workflow, re.MULTILINE):
        findings.append(f'{name}: admission legs must not use Actions cache')
    if re.search(r'(?m)^\s*(?:timeout-minutes|timeout\s+)', jobs.get('admit', '')) \
            or 'continue-on-error' in jobs.get('admit', ''):
        findings.append(f'{name} admit must not declare a timeout or continue on error')
    steps = {job: _steps(body) for job, body in jobs.items()}
    for job, body_steps in steps.items():
        if _job_values(jobs[job], 'name'):
            findings.append(f'{name} {job} must keep its default check name')
        if any(flag in jobs[job] for flag in ('--exclude-label', '--include-label', '--class-tier')):
            findings.append(f'{job} must keep its full population')
        permissions = _job_values(jobs[job], 'permissions')
        if not permissions:
            findings.append(f'{name} job {job} must declare permissions explicitly')
        expected_permissions = ['{}'] if job in ('legs',) else ['{contents: read}']
        if permissions != expected_permissions:
            findings.append(f'{name} job {job} must keep its read-only permissions')
        for step in body_steps:
            run_values = _step_values(step, 'run') + _step_block(step, 'run')
            if any('github.event.' in value or 'github.head_ref' in value for value in run_values):
                findings.append(f'{name} job {job} must pass PR values through env')
            if 'actions/github-script@' in step and any(
                    'github.event.' in value or 'github.head_ref' in value
                    for value in _step_values(step, 'script') + _step_block(step, 'script')):
                findings.append(f'{name} job {job} github-script must pass PR values through env')
    expected = GKE_PR_ARM_JOB_LABELS if arm_variant else GKE_JOB_RUNNERS.get(name, {})
    if corpus_variant:
        expected = {**expected, **GKE_PR_CORPUS_JOB_LABELS}
    for job, label in expected.items():
        actual = _job_values(jobs.get(job, ''), 'runs-on', unquote=False)
        if actual != [label]:
            findings.append(f'{name} job {job} must use {label}')
    counts = {}
    for label in expected.values():
        counts[label] = counts.get(label, 0) + 1
    findings.extend(f'{name}: GKE label {label} expands to {count} jobs; cap is 8'
                    for label, count in counts.items() if count > 8)
    admit_steps = steps.get('admit', [])
    admit = jobs.get('admit', '')
    expected_outputs = [
            '    outputs:', '      allowed: ${{ steps.allowed.outputs.allowed }}',
            '      base_sha: ${{ steps.identity.outputs.base_sha }}',
            '      head_sha: ${{ steps.identity.outputs.head_sha }}',
            '      docs_only: ${{ steps.classify.outputs.docs_only }}',
            '      github_only: ${{ steps.classify.outputs.github_only }}']
    if arm_variant:
        expected_outputs.append('      arm_relevant: ${{ steps.classify.outputs.arm_relevant }}')
    if _job_block(admit, 'outputs') != expected_outputs:
        findings.append(f'{name} admit must publish only the base classifier outputs')
    classify = _step_named(admit_steps, '        id: classify')
    if (_step_values(classify, 'run') != [
            'python3 scripts/ci_docs_only.py --paths "$PATH_FILE" --github-output "$GITHUB_OUTPUT"']
            or _step_values(classify, 'if')
            or _step_values(classify, 'continue-on-error')):
        findings.append(f'{name} admit must classify the complete path file with the base rule')
    for job, marker in (
            ('admit', '      - name: Read the payload-bound compare file list'),
            ('result', '        id: second-classify')):
        reader = _step_named(steps.get(job, []), marker)
        reader_lines = {line.strip() for line in _code(reader)}
        reader_env = '\n'.join(_step_block(reader, 'env')[1:])
        identity_output = 'steps.identity' if job == 'admit' else 'needs.admit'
        bindings = {
            'REPO': '${{ github.repository }}', 'GH_TOKEN': '${{ github.token }}',
            'BASE_SHA': '${{ ' + identity_output + '.outputs.base_sha }}',
            'HEAD_SHA': '${{ ' + identity_output + '.outputs.head_sha }}',
        }
        if job == 'admit':
            endpoint_lines = {'endpoint = f"repos/{repo}/compare/{base}...{head}"'}
            unreadable = 'compare response has no readable files list'
            truncated = 'PR changes 300+ files: admission by compare is truncated'
        else:
            endpoint_lines = {
                'endpoint = (f"repos/{os.environ[\'REPO\']}/compare/"',
                'f"{os.environ[\'BASE_SHA\']}...{os.environ[\'HEAD_SHA\']}")',
            }
            unreadable = 'second compare response is unreadable'
            truncated = 'second compare response is truncated at 300 files'
        required_lines = {
            'rows = response.get("files")',
            'if not isinstance(rows, list):',
            f'raise SystemExit("{unreadable}")',
            'if not isinstance(row, dict):',
            'if row.get("status") == "renamed" and "previous_filename" not in row:',
            'if "previous_filename" in row:',
            'if not paths:',
        } | endpoint_lines
        if (not reader or not required_lines <= reader_lines
                or not any(form.replace('TRUNCATED', truncated) in reader
                           for form in (GKE_COMPARE_TREES, GKE_COMPARE_STOP))
                or any(token in reader for token in (
                    'while True:', 'page = ', 'page +=', 'per_page=', '--paginate',
                    'if len(paths) >= 3000:'))
                or reader.count('["gh", "api", endpoint]') != 1
                or _step_values(reader, 'shell') != ['python3 {0}']
                or any(_job_values(reader_env, key) != [value] for key, value in bindings.items())
                or 'check=True' not in reader or '...{' not in reader):
            findings.append(f'{name} {job} must read the immutable compare list independently')
    identity = _step_named(admit_steps, '        id: identity')
    identity_env = '\n'.join(_step_block(identity, 'env')[1:])
    if (_step_values(identity, 'run') != [GKE_IDENTITY_RUN]
            or _job_values(identity_env, 'DRAFT') != ['${{ toJSON(github.event.pull_request.draft) }}']
            or _job_values(identity_env, 'HEAD_IS_FORK') != [
                '${{ toJSON(github.event.pull_request.head.repo.fork) }}']):
        findings.append(f'{name} admit must refuse drafts and stale or unauthorized identities')
    admitted_jobs = ('preflight', *proofs, NATIVE_X86_JOB)
    if corpus_variant:
        admitted_jobs += ('corpus-gitlink-result',)
    for job in admitted_jobs:
        body = jobs.get(job, '')
        condition = ("${{ needs.admit.outputs.allowed == 'true' }}"
                     if job in ('preflight', 'corpus-gitlink-result') else
                     x86_if if job == NATIVE_X86_JOB else
                     GKE_ARM_PROOF_IF if job == 'build-arm' else GKE_PROOF_IF)
        expected_needs = ['admit']
        if (_needs(body) != expected_needs or _job_values(body, 'if') != [condition]):
            policy = ('for every path class' if job == 'corpus-gitlink-result'
                      else 'and keep its path policy')
            findings.append(f'{name} {job} must follow admission {policy}')
        if _job_block(body, 'strategy') or _job_values(body, 'strategy'):
            findings.append(f'{name} {job} must remain one fixed proof job')
    findings += native_x86_job_findings(jobs.get(NATIVE_X86_JOB, ''), name, pr=True)
    preflight = steps.get('preflight', [])
    preflight_run = _step_named(preflight, '      - name: Run the class-specific preflight')
    if (_step_values(preflight_run, 'run') != [
            'python3 scripts/ci_preflight.py --output-dir build-ci-preflight --tier "$TIER"']
            or _job_values('\n'.join(_step_block(preflight_run, 'env')[1:]), 'TIER') != [GKE_PREFLIGHT_TIER]
            or _step_values(preflight_run, 'if')):
        findings.append(f'{name} preflight must run the selected fast or github-only tier')
    linters = _step_named(preflight, '      - name: Install workflow linters')
    expected_linter = PREFLIGHT_LINTER_RUN.replace('pineforge-actionlint', 'gke-pr-actionlint')
    if (len(preflight) != 3 or not preflight_run
            or _step_values(linters, 'run') != [expected_linter]):
        findings.append(f'{name} preflight must contain only checkout, linters and source checks')
    for job, build_type in (('build', 'Release'), ('build-debug', 'Debug')):
        body_steps = steps.get(job, [])
        smoke = _step_named(body_steps, f'      - name: Verify {build_type}')
        expected_smoke = BUILD_VERIFY_RUN.replace(' --timeout 0', '').replace(
            '-DCMAKE_BUILD_TYPE=Release', f'-DCMAKE_BUILD_TYPE={build_type}')
        if (_step_values(smoke, 'run') != [expected_smoke] or _step_values(smoke, 'if')):
            findings.append(f'{name} {job} must run its complete fast {build_type} smoke')
        install = _step_named(body_steps, '      - name: Install dependencies')
        collector = _step_named(body_steps, '      - name: Retain PR smoke test output')
        valid_collector = (len(body_steps) == 5 and body_steps[-1] == collector
                           and collector.rstrip('\n') == GKE_PR_SMOKE_OUTPUT_STEP.rstrip('\n'))
        if ((len(body_steps) != 4 and not valid_collector) or _step_values(install, 'run') != [
                '| sudo apt-get update sudo DEBIAN_FRONTEND=noninteractive apt-get install -y '
                'libeigen3-dev tzdata-legacy ccache']):
            findings.append(f'{name} {job} must install only its smoke dependencies')
        reviewed = _steps(GKE_PR_SMOKE_STEPS.replace('Release', build_type))
        raw_steps = [step.rstrip('\n') for step in body_steps]
        raw_reviewed = [step.rstrip('\n') for step in reviewed]
        if (len(body_steps) not in (4, 5) or raw_steps[:4] != raw_reviewed
                or (len(body_steps) == 5 and body_steps[-1] != collector)
                or any(_job_values(scope, key) for scope in (workflow, jobs.get(job, ''))
                       for key in ('defaults', 'env'))
                or _job_values(jobs.get(job, ''), 'continue-on-error')):
            findings.append(f'{name} {job} must retain exactly its four smoke steps '
                            'and optional pinned final output collector')
        if len(body_steps) == 5 and collector.rstrip('\n') != GKE_PR_SMOKE_OUTPUT_STEP.rstrip('\n'):
            findings.append(f'{name} {job} must retain the pinned always-upload '
                            'PR smoke output collector')
    if arm_variant:
        arm_steps = steps.get('build-arm', [])
        if any(_CONTINUE_ON_ERROR.match(line) for line in _code(jobs['build-arm'])):
            findings.append(f'{name} build-arm must not continue on error')
        if any(_step_values(step, key) for step in arm_steps
               for key in ('env', 'shell', 'working-directory')):
            findings.append(f'{name} build-arm steps must not set env, shell or working-directory')
        # Every CI round fits 15 minutes: arm64 runs the same fast Debug smoke as
        # build-debug; the full Debug profile on arm64 runs outside GitHub CI.
        arm_names = ('Require the arm64 machine', 'Checkout the admitted head', 'Set up Python',
                     'Install dependencies', 'Verify Debug')
        if [_step_values(step, 'name') for step in arm_steps] != [[name] for name in arm_names]:
            findings.append(f'{name} build-arm must keep its arm64 smoke setup')
        arm_machine = _step_named(arm_steps, '      - name: Require the arm64 machine')
        if (_step_values(arm_machine, 'run') != ['| test "$(uname -m)" = aarch64']
                or _step_values(arm_machine, 'if')):
            findings.append(f'{name} build-arm must fail unless the machine is aarch64')
        arm_python = _step_named(arm_steps, '      - name: Set up Python')
        debug_python = _step_named(steps.get('build-debug', []), '      - name: Set up Python')
        if not arm_python or _code(arm_python) != _code(debug_python):
            findings.append(f'{name} build-arm must use the same pinned Python setup as build-debug')
        arm_install = _step_named(arm_steps, '      - name: Install dependencies')
        if (_step_values(arm_install, 'run') != [
                '| sudo apt-get update sudo DEBIAN_FRONTEND=noninteractive apt-get install -y '
                'libeigen3-dev tzdata-legacy ccache']
                or _step_values(arm_install, 'if')):
            findings.append(f'{name} build-arm must install only its smoke dependencies')
        arm_verify = _step_named(arm_steps, '      - name: Verify Debug')
        expected_arm = BUILD_VERIFY_RUN.replace(' --timeout 0', '').replace(
            '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_BUILD_TYPE=Debug')
        if _step_values(arm_verify, 'run') != [expected_arm] or _step_values(arm_verify, 'if'):
            findings.append(f'{name} build-arm must run the complete fast Debug smoke')
    subset = _step_named(steps.get('corpus-parity-subset', []),
                         '      - name: Check TradingView parity over the pull-request subset')
    if (_step_values(subset, 'run') != [f'{PARITY_COMMAND} --subset']
            or _step_values(subset, 'if') or _step_values(subset, 'continue-on-error')):
        findings.append(f'{name} corpus-parity-subset must run its unconditional inline subset command')
    if corpus_variant:
        corpus = jobs['corpus-gitlink-result']
        corpus_steps = steps['corpus-gitlink-result']
        job_keys = [line.strip().split(':', 1)[0] for line in _code(corpus)
                    if _indent(line) == 4]
        if job_keys != ['needs', 'if', 'runs-on', 'permissions', 'steps']:
            findings.append(f'{name} corpus-gitlink-result must keep only its admitted job keys')
        corpus_names = ('Checkout the base tree', 'Checkout the admitted head', 'Set up Python',
                        'Require validation of the proposed corpus commit')
        if [_step_values(step, 'name') for step in corpus_steps] != [[label] for label in corpus_names]:
            findings.append(f'{name} corpus-gitlink-result must keep its four ordered steps')
        # Two distinct immutable checkouts: only the base supplies executable
        # checker text, while the proposed head is repository data.
        for label, path, output in (
                ('Checkout the base tree', 'base', 'base_sha'),
                ('Checkout the admitted head', 'head', 'head_sha')):
            checkout = _step_named(corpus_steps, '      - name: ' + label)
            expected_checkout = [
                '      - name: ' + label,
                '        uses: actions/checkout@11d5960a326750d5838078e36cf38b85af677262 # v4.4.0',
                '        with:',
                '          repository: ${{ github.repository }}',
                '          ref: ${{ needs.admit.outputs.' + output + ' }}',
                '          path: ' + path,
            ]
            if path == 'head':
                expected_checkout.append('          fetch-depth: 0')
            expected_checkout.append('          persist-credentials: false')
            if _code(checkout) != expected_checkout:
                findings.append(f'{name} corpus-gitlink-result must keep its exact {path} checkout')
        corpus_python = _step_named(corpus_steps, '      - name: Set up Python')
        debug_python = _step_named(steps.get('build-debug', []), '      - name: Set up Python')
        expected_python = [
            '      - name: Set up Python',
            '        uses: actions/setup-python@a26af69be951a213d495a4c3e4e4022e16d87065 # v5.6.0',
            '        with:',
            "          python-version: '3.12'",
        ]
        if (_code(corpus_python) != expected_python
                or _code(corpus_python) != _code(debug_python)):
            findings.append(f'{name} corpus-gitlink-result must use the same pinned Python setup as build-debug')
        corpus_check = _step_named(
            corpus_steps, '      - name: Require validation of the proposed corpus commit')
        if _code(corpus_check) != [
                '      - name: Require validation of the proposed corpus commit',
                '        env:',
                '          GH_TOKEN: ${{ github.token }}',
                '          BASE_SHA: ${{ needs.admit.outputs.base_sha }}',
                '          HEAD_SHA: ${{ needs.admit.outputs.head_sha }}',
                '        run: python3 base/scripts/check_corpus_gitlink_result.py --repo head '
                '--base "$BASE_SHA" --head "$HEAD_SHA"']:
            findings.append(f'{name} corpus-gitlink-result must run only the base checker over head data')
    legs = jobs.get('legs', '')
    legs_if = GKE_PROOF_IF.replace('${{ ', '${{ always() && ', 1)
    legs_needs = ['admit', *proofs]
    legs_needs.insert(-1, NATIVE_X86_JOB)
    if (_needs(legs) != legs_needs
            or _job_values(legs, 'if') != [legs_if]
            or [_code(step) for step in steps.get('legs', [])] != [_code(legs_step)]):
        findings.append(f'{name} legs must require every selected proof')
    result_step = _step_named(steps.get('result', []),
                              '      - name: Require an independently consistent successful result')
    if (_needs(jobs.get('result', '')) != result_needs
            or _job_values(jobs.get('result', ''), 'if') != ['always()']
            or _code(result_step) != _code(result_template)):
        corpus_requirement = ', corpus validation' if corpus_variant else ''
        findings.append(f'{name} result must require admission, preflight, native x86'
                        f'{corpus_requirement} and consistent proof results')
    if not admit_steps or 'id: allowed' not in admit_steps[-1] \
            or 'allowed=true' not in admit_steps[-1] \
            or any('allowed=true' in step for step in admit_steps[:-1]):
        findings.append(f'{name} admit must set allowed only in its final step')
    for job in ('admit', 'result'):
        for step in steps.get(job, []):
            if any(value.startswith('actions/checkout@') for value in _step_values(step, 'uses')):
                inputs = '\n'.join(_step_block(step, 'with')[1:])
                if _job_values(inputs, 'persist-credentials') != ['false']:
                    findings.append(f'{name} {job} checkout must disable persisted credentials')
                if 'github.event.pull_request.head' in step or 'github.head_ref' in step:
                    findings.append(f'{name} {job} checkout must not use the PR head ref')
                ref = '${{ github.sha }}' if job == 'admit' else '${{ needs.admit.outputs.base_sha }}'
                if (_job_values(inputs, 'repository') != ['${{ github.repository }}']
                        or _job_values(inputs, 'ref') != [ref]):
                    findings.append(f'{name} {job} checkout must use the base tree')
    for job in ('preflight', *proofs, NATIVE_X86_JOB):
        if job not in jobs:
            continue
        checkout_steps = [step for step in steps[job]
                          if _step_values(step, 'uses') and
                          _step_values(step, 'uses')[0].startswith('actions/checkout@')]
        if len(checkout_steps) != 1:
            findings.append(f'{name} {job} must have one head checkout')
            continue
        step = checkout_steps[0]
        inputs = '\n'.join(_step_block(step, 'with')[1:])
        if _job_values(inputs, 'repository') != ['${{ github.repository }}'] \
                or _job_values(inputs, 'ref') != ['${{ needs.admit.outputs.head_sha }}'] \
                or _job_values(inputs, 'persist-credentials') != ['false']:
            findings.append(f'{name} {job} checkout must use the admitted immutable head')
    return list(dict.fromkeys(findings))


def _admit_sources(workflows_dir: Path) -> tuple[dict[str, str], list[str]]:
    """Read only the fetched .github layout and reject links or decode errors."""
    findings = []
    sources: dict[str, str] = {}
    allowed = ('.github/actionlint.yaml', '.github/workflows/', '.github/actions/')
    for path in sorted(workflows_dir.rglob('*')):
        if not path.is_file():
            continue
        relative = path.relative_to(workflows_dir).as_posix()
        if not (relative == allowed[0] or relative.startswith(allowed[1:])
                or relative.startswith(allowed[2:])):
            findings.append(f'{relative}: fetched file is outside .github')
            continue
        if path.is_symlink():
            findings.append(f'{relative}: fetched file must not be a symlink')
            continue
        try:
            sources[relative] = path.read_bytes().decode('utf-8')
        except UnicodeDecodeError:
            findings.append(f'{relative}: fetched blob is not valid UTF-8')
    return sources, findings


def _admit_actionlint_findings(workflows_dir: Path, sources: dict[str, str]) -> list[str]:
    """Run actionlint before the text rules over the fetched directory."""
    # The workflow tree is PR data; the label declaration comes from the
    # checked-out base tree that owns this checker.
    config = ROOT / '.github/actionlint.yaml'
    files = sorted(str(workflows_dir / name) for name in sources
                   if name.startswith('.github/workflows/')
                   and Path(name).suffix in ('.yml', '.yaml'))
    if not config.is_file() or not files:
        return ['admit actionlint: fetched workflow set or actionlint config is missing']
    try:
        result = subprocess.run(['actionlint', '-config-file', str(config), *files],
                                cwd=workflows_dir, capture_output=True)
    except OSError as error:
        return [f'admit actionlint: cannot run actionlint: {error}']
    if result.returncode:
        output = (result.stdout + result.stderr).decode('utf-8', 'replace').strip()
        return [f'admit actionlint refused fetched workflows: {output or result.returncode}']
    return []


def admit_rule_findings(workflows_dir: Path, *, run_actionlint: bool = True) -> list[str]:
    """The data-only rule entry used by pull_request_target admission."""
    sources, findings = _admit_sources(workflows_dir)
    findings += admit_shape_findings(sources)
    if run_actionlint and not findings:
        findings += _admit_actionlint_findings(workflows_dir, sources)
    if findings:
        return list(dict.fromkeys(findings))
    workflows = {Path(name).name: text for name, text in sources.items()
                 if name.startswith('.github/workflows/')}
    action_findings = admit_yaml_findings(sources)
    action_findings += action_pin_findings(sources)
    action_findings += gke_admit_workflow_findings(workflows.get('gke-pr.yml', ''))
    action_findings += trusted_cache_findings(sources)
    action_findings += runner_findings(workflows)
    return list(dict.fromkeys(action_findings))


def _job_values(body: str, key: str, *, unquote: bool = True) -> list[str]:
    """Every value of a job-level key, a block value's lines folded onto one."""
    lines = body.split('\n')
    code = _code(body)
    if not code:
        return []
    depth = _indent(code[0])
    values = []
    for index, line in enumerate(lines):
        first = _key_value(line, key) if _indent(line) == depth else None
        if first is None:
            continue
        parts = [first]
        for follow in lines[index + 1:]:
            if follow.strip() and _indent(follow) <= depth:
                break
            parts.append(follow)
        value = ' '.join(re.sub(r'\s+#.*$', '', part).strip() for part in parts
                         if part.strip() and not part.lstrip().startswith('#'))
        quoted = re.fullmatch(r'"([^"]*)"|\'([^\']*)\'', value)
        values.append(next(group for group in quoted.groups() if group is not None)
                      if quoted and unquote else value)
    return values


def _job_block(body: str, key: str) -> list[str]:
    """A job-level key's code lines, its own and every one under it."""
    lines = body.split('\n')
    code = _code(body)
    depth = _indent(code[0]) if code else 0
    for index, line in enumerate(lines):
        if _indent(line) == depth and _key_value(line, key) == '':
            block = [line]
            for follow in lines[index + 1:]:
                if follow.strip() and _indent(follow) <= depth:
                    break
                block.append(follow)
            return [re.sub(r'\s+#.*$', '', line) for line in _code('\n'.join(block))]
    return []


_PRIVATE_KEY_WORD = re.compile(r'private[-_]?key', re.IGNORECASE)
_SECRET_REFERENCE = re.compile(
    r'\bsecrets\s*(?:\.\s*([A-Za-z_]\w*)|\[([^\]]+)\])', re.IGNORECASE)
_APP_MINT_SCRIPT = re.compile(
    r'\bapp/installations/[^\s]*?/access_tokens\b|@octokit/auth-app'
    r'|\b(?:createAppAuth|GithubIntegration|(?:github\.)?Auth\.AppAuth)\s*\(',
    re.IGNORECASE)


def _literal_environment_name(value: str) -> bool:
    """Accept a nonempty string scalar, never an expression or YAML collection."""
    code, _, _ = _action_yaml_visible(value)
    if _ACTION_YAML_QUOTED.fullmatch(code):
        name = code[1:-1]
    else:
        if (not code or _action_yaml_value(code, whole_key=True, sequence=[]) is not None
                or code.startswith(('{', '[', '|', '>'))
                or code.casefold() in {'null', '~', 'true', 'false', 'yes', 'no', 'on', 'off'}
                or re.fullmatch(
                    r'[-+]?(?:0x[0-9a-f_]+|0o[0-7_]+|0b[01_]+'
                    r'|(?:[0-9][0-9_]*(?:\.[0-9_]*)?|\.[0-9_]+)'
                    r'(?:e[-+]?[0-9_]+)?|\.inf|\.nan)', code, re.IGNORECASE)):
            return False
        name = code
    return bool(name.strip()) and '${{' not in name


def _literal_job_environment(body: str) -> bool:
    values = _job_values(body, 'environment', unquote=False)
    if len(values) != 1:
        return False
    block = _job_block(body, 'environment')
    if block:
        names = _job_values('\n'.join(block[1:]), 'name', unquote=False)
        return len(names) == 1 and _literal_environment_name(names[0])
    return _literal_environment_name(values[0])


def _private_key_handoff(text: str) -> bool:
    """Recognize key-named secrets and secret-fed private-key inputs/arguments."""
    lines = [_action_yaml_visible(line)[0] for line in _code(text)]
    for match in _SECRET_REFERENCE.finditer('\n'.join(lines)):
        if _PRIVATE_KEY_WORD.search(match.group(1) or match.group(2)):
            return True
    for index, line in enumerate(lines):
        if not _PRIVATE_KEY_WORD.search(line):
            continue
        value = [line]
        # A private-key input/env may be a block scalar. Do not let an
        # unrelated sibling's secret turn a non-secret key into a handoff.
        for follow in lines[index + 1:]:
            if _indent(follow) <= _indent(line):
                break
            value.append(follow)
        if _SECRET_REFERENCE.search('\n'.join(value)):
            return True
    return False


def _uses_app_token(workflow: str, body: str) -> bool:
    """Share the visible App mint/private-key indicators between both guards."""
    references = (reference for _, _, reference, _ in
                  action_uses({'workflow': body}, findings=[]))
    action_mint = any(reference.partition('@')[0].casefold()
                      in {'actions/create-github-app-token', 'tibdex/github-app-token'}
                      for reference in references)
    text = '\n'.join(_job_values(workflow, 'env')) + '\n' + body
    return bool(action_mint or _private_key_handoff(text)
                or _APP_MINT_SCRIPT.search('\n'.join(_code(text))))


def app_token_environment_findings(workflows: dict[str, str]) -> list[str]:
    """Require an environment for every visible App mint/private-key handoff.

    The contract's action-pin lint rejects YAML outside its reviewed block
    subset (including quoted keys and flow mappings); the runner contract
    refuses unreadable job mappings. Neither shape can silently bypass this
    job scan. Script/API signatures are conservative human-review indicators,
    not shell/Python/JavaScript interpretation or transitive action inspection.
    """
    findings = []
    for name, workflow in workflows.items():
        for job, body in _jobs(workflow).items():
            if not _uses_app_token(workflow, body):
                continue
            if not _literal_job_environment(body):
                findings.append(
                    f'{name} job {job}: App-token minting/private-key use requires a '
                    'literal, non-empty environment; review other minting methods by hand')
    return findings


def _counted_text(body: str) -> str:
    """A job's code for the core-count rule: comments, step names and the
    hashFiles() arguments of cache keys -- names of files, not commands -- out."""
    lines = [re.sub(r'\s+#.*$', '', line) for line in _code(body)
             if not re.match(r'\s*(?:-\s+)?name\s*:', line)]
    return re.sub(r'hashFiles\([^)]*\)', '', '\n'.join(lines))


def _sized(text: str, command: str | None) -> bool:
    """Whether a job's work runs at the runner's core count.

    Counted over the whole job, in order, so no line, block or chaining form
    matters: every ci_verify call carries one core-count --jobs before the next
    call, no other --jobs spelling appears, and every JOBS and parity-script
    mention is part of the one parity command.
    """
    marks = sorted([(match.start(), 'C') for match in _VERIFY_CALL.finditer(text)]
                   + [(match.start(), 'N') for match in _NATIVE_X86_CALL.finditer(text)]
                   + [(match.start(), 'F' if text.startswith(
                       (f'--jobs {CORES}', f'--jobs={CORES}'), match.start()) else 'U')
                      for match in _JOBS_FLAG.finditer(text)])
    calls = ''.join(kind for _, kind in marks)
    parity = text.count(PARITY_COMMAND)
    allowed_calls = ({VERIFY: r'(?:CF)*', NATIVE_X86_COMMAND: r'(?:NF)*'}
                     .get(command, r''))
    return (re.fullmatch(allowed_calls, calls) is not None
            and len(re.findall(r'\bJOBS\s*[:=]', text)) == parity
            and text.count(PARITY) == parity
            and (command not in (VERIFY, NATIVE_X86_COMMAND) or bool(calls))
            and (command != PARITY or parity > 0))


def _events(workflow: str) -> set[str] | None:
    """The events that start a workflow, or None when the on key cannot be read."""
    matches = list(_ON_KEY.finditer(workflow))
    if len(matches) != 1:
        return None
    match = matches[0]
    inline = match.group(1).strip()
    if inline:
        if inline[0] in '>|&*!' or (inline[0] in '[{'
                                     and inline[-1] != {'[': ']', '{': '}'}[inline[0]]):
            return None
        return set(re.findall(r'[A-Za-z_]+', inline)) or None
    block = workflow[match.end():]
    after = re.search(r'^[^\s#]', block, re.MULTILINE)
    block = block[:after.start()] if after else block
    keys = [line for line in _code(block) if _indent(line) <= 2]
    events = [re.fullmatch(r'  ([A-Za-z_]+):(?:[ \t].*)?', line) for line in keys]
    if not keys or not all(events):
        return None
    return {event.group(1) for event in events}


def _effective_permissions(workflow: str, body: str) -> list[str]:
    """A job permission declaration replaces the workflow's token scopes."""
    return _job_values(body, 'permissions') or _job_values(workflow, 'permissions')


def _private_key_inputs(text: str) -> bool:
    """Recognize key inputs/material in env, action inputs and run scopes."""
    scopes: list[tuple[int, str]] = []
    for raw in _code(text):
        line = _action_yaml_visible(raw)[0]
        depth = _indent(raw)
        while scopes and depth <= scopes[-1][0]:
            scopes.pop()
        key = re.match(r'''(?:-\s+)?(["']?)([A-Za-z_][\w-]*)\1[ \t]*:(?:[ \t]|$)''',
                       line.strip())
        if (key and scopes and scopes[-1][1] in {'env', 'with'}
                and _PRIVATE_KEY_WORD.search(key.group(2))):
            return True
        if key:
            scopes.append((depth, key.group(2)))
        if (any(scope == 'run' for _, scope in scopes)
                and re.search(r'(?<![\w-])--private[-_]?key(?:=|\s)', line,
                              re.IGNORECASE)):
            return True
        if (any(scope in {'env', 'with', 'run'} for _, scope in scopes)
                and re.search(r'-----BEGIN (?:[A-Z0-9]+ )*PRIVATE KEY-----', line)):
            return True
    return False


def _holds_credentials(workflow: str, body: str, *, effective_permissions: bool = False,
                       strict: bool = False) -> bool:
    """L6: non-GITHUB_TOKEN secrets, OIDC writes or a deployment environment.

    Existing VM checks conservatively include workflow permissions. GKE checks
    use the job's effective scopes. Bracket/dynamic secret access and inherited
    reusable-workflow secrets must not bypass either rule. ``strict`` is
    reserved for the token-only prebuilt artifact job; other callers retain
    the main workflow's comment-stripped credential scan.
    """
    if (_job_values(body, 'environment')
            or _job_values(body, 'secrets') == ['inherit']):
        return True
    permissions = (_effective_permissions(workflow, body) if effective_permissions else
                   _job_values(workflow, 'permissions') + _job_values(body, 'permissions'))
    oidc_write = r'''(?<![\w-])["']?id-token["']?\s*:\s*(?:"write"|'write'|write)(?=$|[\s,}])'''
    if any(value == 'write-all' or re.search(oidc_write, value, re.IGNORECASE)
           for value in permissions):
        return True

    if strict:
        # Expressions expand even in script comments; retain every raw byte.
        # Other jobs' App credentials are not inherited by the artifact job.
        header = _JOBS_KEY.split(workflow, maxsplit=1)[0]
        inherited_env = []
        in_env = False
        for line in workflow.split('\n'):
            if line.strip() and _indent(line) == 0 and not line.startswith('#'):
                in_env = _key_value(line, 'env') is not None
            if in_env:
                inherited_env.append(line)
        text = header + '\n' + body + '\n' + '\n'.join(inherited_env)
        if (_uses_app_token(workflow, body)
                or _private_key_inputs(body + '\n' + '\n'.join(inherited_env))):
            return True
        # A whole/dynamic secrets context cannot prove GITHUB_TOKEN-only use.
        # Prose may mention secrets; inspect expressions without cutting hashes
        # or treating a quoted }} (including doubled quotes) as their end.
        for expression in re.finditer(r'\$\{\{', text):
            end, in_string = expression.end(), False
            while end < len(text):
                if text[end] == "'":
                    if in_string and text.startswith("''", end):
                        end += 2
                        continue
                    in_string = not in_string
                elif not in_string and text.startswith('}}', end):
                    break
                end += 1
            value = text[expression.end():end]
            if any(_SECRET_REFERENCE.match(value, context.start()) is None
                   for context in re.finditer(r'\bsecrets\b', value, re.IGNORECASE)):
                return True
    else:
        text = '\n'.join(re.sub(r'\s+#.*$', '', line) for line in _code(body))
        text += '\n' + '\n'.join(_job_values(workflow, 'env'))
    for match in _SECRET_REFERENCE.finditer(text):
        if match.group(1) is not None:
            if match.group(1).upper() != 'GITHUB_TOKEN':
                return True
        elif match.group(2).strip().upper() not in ("'GITHUB_TOKEN'", '"GITHUB_TOKEN"'):
            return True
    return False


def _job_environment_is(body: str, expected: str) -> bool:
    """Recognize one exact literal environment name, including mapping form."""
    if not _literal_job_environment(body):
        return False
    values = _job_values(body, 'environment', unquote=False)
    block = _job_block(body, 'environment')
    if block:
        values = _job_values('\n'.join(block[1:]), 'name', unquote=False)
    if len(values) != 1:
        return False
    code, _, _ = _action_yaml_visible(values[0])
    if _ACTION_YAML_QUOTED.fullmatch(code):
        code = code[1:-1]
    return code == expected


def release_credential_findings(workflow: str, name: str = 'release.yml') -> list[str]:
    """Keep the protected release environment and App credential surface isolated."""
    findings = []
    for job, body in _jobs(workflow).items():
        if job in ('release', 'notify-hub'):
            continue
        # Only the exact split x86 job may mint its dedicated registry-reader
        # token. No credentials file/export, release secret or neighboring
        # OIDC job is covered by this exception.
        if (name == 'release.yml' and job == 'prebuilt-x86'
                and _release_split_toolchain_reader_is_pinned(workflow, body)):
            continue
        # strict=True admits the existing GITHUB_TOKEN-only prebuilt surface,
        # while refusing any other secret, inherited environment, OIDC write,
        # App mint or private-key handoff.
        if _job_environment_is(body, 'release') or _holds_credentials(
                workflow, body, strict=True):
            findings.append(f'{name} job {job} must not receive the protected release '
                            'environment or release credentials')
    return findings


def _runner_value(value: str) -> str | list[str]:
    """Compare literal runner arrays as arrays; expressions remain exact pins."""
    try:
        labels = json.loads(value)
    except ValueError:
        return value
    return labels if isinstance(labels, list) and all(isinstance(x, str) for x in labels) else value


POST_EVENTS = frozenset(('push', 'schedule', 'workflow_dispatch'))


def workflow_event_routes(workflows: dict[str, str]) -> dict[str, set[str]]:
    """Follow local reusable calls to a fixed point; job ifs cannot excuse routing."""
    routes = {name: (_events(workflow) or set()) - {'workflow_call'}
              for name, workflow in workflows.items()}
    edges = [(name, value.removeprefix('./.github/workflows/'))
             for name, workflow in workflows.items()
             for body in _jobs(workflow).values()
             for value in _job_values(body, 'uses')
             if value.startswith('./.github/workflows/')]
    changed = True
    while changed:
        changed = False
        for caller, callee in edges:
            if callee in routes and not routes[caller] <= routes[callee]:
                routes[callee].update(routes[caller])
                changed = True
    return routes


def workflow_fleet_findings(workflows: dict[str, str]) -> list[str]:
    """Pin each event fleet, apart from the fixed hosted and release exceptions."""
    findings = []
    routes = workflow_event_routes(workflows)
    for name, workflow in workflows.items():
        if name == 'gke-pr.yml':
            continue
        # Per-job release/probe pins are checked by runner_findings; the probe
        # shares release.yml's App credential and uses the protected fleet.
        if name in RELEASE_JOB_RUNNERS:
            continue
        events = _events(workflow)
        reachable = routes[name]
        if events is None:
            findings.append(f'{name} must use readable events for fleet routing')
        # The one workflow that a pull request and a manual dispatch both start: it holds
        # no credential but the corpus's read key, and its jobs name their images themselves.
        both = name == MAC_PARITY_WORKFLOW and reachable == {'pull_request', 'workflow_dispatch'}
        if 'pull_request' in reachable and reachable & POST_EVENTS and not both:
            findings.append(f'{name} must split pull_request and post-merge events into separate workflows')
        runner = POST_RUNNER if reachable & POST_EVENTS else PR_RUNNER
        event_class = 'post-merge events' if reachable & POST_EVENTS else 'pull_request'
        fixed_hosted = {job: label for job, label in HOSTED_JOB_RUNNERS.get(name, {}).items()
                        if label in (HOSTED_X86_RUNNER, HOSTED_MAC_RUNNER) or name == MAC_PARITY_WORKFLOW
                        or (reachable & POST_EVENTS and 'pull_request' not in reachable)}
        if not reachable:
            findings.append(f'{name} must have a reachable event for fleet routing')
        for job, body in _jobs(workflow).items():
            # runner_findings pins this exact job's runner and metadata.
            # A PR caller disables the arm64/promotion exceptions through calls.
            if job in fixed_hosted:
                continue
            uses = _job_values(body, 'uses')
            if uses:
                for value in uses:
                    callee = value.removeprefix('./.github/workflows/')
                    if (not value.startswith('./.github/workflows/') or callee not in workflows
                            or 'workflow_call' not in (_events(workflows.get(callee, '')) or set())):
                        findings.append(f'{name} job {job} must call a readable local reusable workflow')
                if not _job_values(body, 'runs-on'):
                    continue
            values = _job_values(body, 'runs-on', unquote=False)
            if [_runner_value(value) for value in values] != [_runner_value(runner)]:
                findings.append(f'{name} job {job} must run on {runner} for {event_class}')
    return findings


def _workflow_runner(workflow: str) -> str:
    """The fixed route for a directly triggered, authz-pinned workflow."""
    return POST_RUNNER if (_events(workflow) or set()) & POST_EVENTS else PR_RUNNER


def _authz_header(name: str) -> str:
    # Every scoped workflow's authz job runs on the hosted x86 image; the canon
    # step hash and all header keys stay pinned, so no per-workflow variance remains.
    runner = GKE_LIGHT_JOB_RUNNERS.get(name, {}).get('authz', HOSTED_X86_RUNNER)
    return AUTHZ_JOB_HEADER.replace('runs-on: ubuntu-24.04', f'runs-on: {runner}')


_GKE_ROUTE = re.compile(r'(?<![\w.-])gke-[\w.-]+', re.IGNORECASE)
_GKE_SCALE_LABEL = re.compile(
    r'(?<![\w.-])gke-(?:ondemand-)?\d+cpu-\d+gb-(?:amd64|arm64)(?:-(?:128|256)gb)?(?![\w.-])')
_GKP_ROUTE = re.compile(r'(?<![\w.-])gkp-[\w.-]+', re.IGNORECASE)
_GKP_SCALE_LABEL = re.compile(r'gkp-(?:od-)?\d+cpu-\d+gb-amd64(?:-\d+gb)?')


def _native_runner_matrix(name: str, job: str, body: str) -> bool:
    """Only the two pinned native sanitizer rows may select a GKE runner by matrix."""
    return (name == 'native-live.yml' and job == 'native-live'
            and _job_values(body, 'runs-on', unquote=False) == [GKE_MATRIX_RUNNER]
            and len(_job_values(body, 'strategy')) == 1
            and _job_block(body, 'strategy') == _code(NATIVE_STRATEGY))


def _matrix_rows(body: str) -> list[dict[str, str]] | None:
    """Expand literal axes and include/exclude rows; expressions fail closed."""
    strategy = '\n'.join(_job_block(body, 'strategy')[1:])
    if not strategy:
        return None if _job_values(body, 'strategy') else [{}]
    if not _job_values(strategy, 'matrix'):
        return [{}]
    matrix = _job_block(strategy, 'matrix')[1:]
    if not matrix:
        return None
    axes: dict[str, list[str]] = {}
    includes: list[dict[str, str]] = []
    excludes: list[dict[str, str]] = []
    index = 0
    while index < len(matrix):
        header = re.fullmatch(r'        ([A-Za-z_]\w*):(?: (.*))?', matrix[index])
        if not header:
            return None
        key, value = header.group(1), header.group(2) or ''
        index += 1
        children = []
        while index < len(matrix) and _indent(matrix[index]) > 8:
            children.append(matrix[index])
            index += 1
        if key in axes or key in ('include', 'exclude') and value:
            return None
        if key in ('include', 'exclude'):
            rows = []
            for line in children:
                # release.yml includes a literal runner label array. Keep its
                # value intact for the same runner reader used for runs-on.
                item = re.fullmatch(r'          - ([A-Za-z_]\w*): ([^{}]+)', line)
                follow = re.fullmatch(r'            ([A-Za-z_]\w*): ([^{}]+)', line)
                if item:
                    rows.append({item.group(1): item.group(2).strip().strip('\'"')})
                elif follow and rows and follow.group(1) not in rows[-1]:
                    rows[-1][follow.group(1)] = follow.group(2).strip().strip('\'"')
                else:
                    return None
            if not rows:
                return None
            (includes if key == 'include' else excludes).extend(rows)
        elif value:
            if children or not re.fullmatch(r'\[[^{}\[\]]+\]', value):
                return None
            values = [part.strip().strip('\'"') for part in value[1:-1].split(',')]
            if any(not part or '${{' in part for part in values):
                return None
            axes[key] = values
        else:
            # An object-valued axis (platform.os) is one value per block item.
            values = []
            for line in children:
                item = re.fullmatch(r'          - (.+)', line)
                if item:
                    values.append(item.group(1))
                elif not values or _indent(line) != 12:
                    return None
                else:
                    # Retain field boundaries for matrix.platform.runner and
                    # other dotted references read through _job_values.
                    values[-1] += '\n' + line.strip()
            if not values or any('${{' in part for part in values):
                return None
            axes[key] = values
    originals = [{}] if axes else []
    for key, values in axes.items():
        originals = [dict(row, **{key: value}) for row in originals for value in values]
    originals = [row for row in originals
                 if not any(all(row.get(key) == value for key, value in excluded.items())
                            for excluded in excludes)]
    rows = [row.copy() for row in originals]
    for included in includes:
        matches = [index for index, row in enumerate(originals)
                   if all(key not in axes or row.get(key) == value
                          for key, value in included.items())]
        if matches:
            for index in matches:
                rows[index].update(included)
        else:
            rows.append(included.copy())
    return rows


def _resolved_runner_values(workflow: str, body: str) -> tuple[list[str], bool]:
    """Resolve static runner possibilities with the existing job/matrix readers.

    This is deliberately not a general Actions expression evaluator. Unknown
    output/vars/input references fail closed in the allowlist stage. Conditions
    may select either literal branch; job ifs never excuse group membership.
    """
    def key_values(text: str, key: str) -> list[str]:
        block = _job_block(text, key)[1:]
        if block and all(line.strip().startswith('- ') for line in block):
            return [line.strip()[2:] for line in block]
        return _job_values(text, key)

    def combine(values: list[str], stack: tuple[str, ...]) -> list[str] | None:
        resolved = [resolve(value, stack) for value in values]
        return (None if any(value is None for value in resolved)
                else [label for value in resolved for label in value])

    def interpolate(value: str, stack: tuple[str, ...]) -> list[str] | None:
        value = value.strip()
        if _ACTION_YAML_QUOTED.fullmatch(value):
            value = value[1:-1]
        possibilities, end = [''], 0
        for match in re.finditer(r'\$\{\{(.*?)\}\}', value):
            choices = expression(match.group(1), stack)
            if choices is None or len(possibilities) * len(choices) > 256:
                return None
            possibilities = [prefix + value[end:match.start()] + choice
                             for prefix in possibilities for choice in choices]
            end = match.end()
        return [prefix + value[end:] for prefix in possibilities]

    def context_values(values: list[str], stack: tuple[str, ...]) -> list[str] | None:
        # Preserve JSON strings until fromJSON explicitly decodes them.
        expanded = [interpolate(value, stack) for value in values]
        return (None if any(value is None for value in expanded)
                else [item for value in expanded for item in value])

    matrix: list[dict[str, str]] | None = None
    matrix_read = False

    def expression(value: str, stack: tuple[str, ...]) -> list[str] | None:
        nonlocal matrix, matrix_read
        value = value.strip()
        if value in stack or len(stack) >= 16:
            return None
        stack = (*stack, value)
        if _ACTION_YAML_QUOTED.fullmatch(value):
            return [value[1:-1].replace("''", "'")]
        context = re.fullmatch(r'(matrix|env)\.([A-Za-z_]\w*(?:\.[A-Za-z_]\w*)*)', value)
        if context:
            kind, key = context.groups()
            if kind == 'matrix':
                axis, *fields = key.split('.')
                if not matrix_read:
                    matrix, matrix_read = _matrix_rows(body), True
                if matrix is None or any(axis not in row for row in matrix):
                    return None
                values = [row[axis] for row in matrix]
                for field in fields:
                    nested = [_job_values(item, field) for item in values]
                    if any(len(items) != 1 for items in nested):
                        return None
                    values = [items[0] for items in nested]
                return context_values(values, stack)
            for owner in (body, workflow):
                environment = '\n'.join(_job_block(owner, 'env')[1:])
                values = _job_values(environment, key)
                if values:
                    return context_values(values, stack) if len(values) == 1 else None
            return None
        decoded = re.fullmatch(r'fromJSON\((.*)\)', value, re.IGNORECASE)
        if decoded:
            encoded = expression(decoded.group(1), stack)
            if encoded is None:
                return None
            values = []
            for item in encoded:
                try:
                    parsed = json.loads(item)
                except ValueError:
                    return None
                if isinstance(parsed, str):
                    values.append(parsed)
                elif isinstance(parsed, list) and all(isinstance(label, str) for label in parsed):
                    values.extend(parsed)
                else:
                    return None
            return values
        branches = re.fullmatch(r'[^&|]+\s*&&\s*(.+?)\s*\|\|\s*(.+)', value)
        if branches:
            left = expression(branches.group(1), stack)
            right = expression(branches.group(2), stack)
            return None if left is None or right is None else left + right
        return None

    def resolve(value: str, stack: tuple[str, ...]) -> list[str] | None:
        value = value.strip()
        if _ACTION_YAML_QUOTED.fullmatch(value):
            value = value[1:-1]
        if value.startswith('['):
            parsed = _runner_value(value)
            parts = parsed if isinstance(parsed, list) else _admit_flow_parts(value)
            return None if parts is None else combine(parts, stack)
        matches = list(re.finditer(r'\$\{\{(.*?)\}\}', value))
        if matches:
            possibilities = interpolate(value, stack)
            return None if possibilities is None else combine(possibilities, stack)
        return [value] if re.fullmatch(r'[A-Za-z0-9_.-]+', value) else None

    runners = key_values(body, 'runs-on')
    if not runners:
        return [], bool(_job_values(body, 'uses'))
    mapping = '\n'.join(_job_block(body, 'runs-on')[1:])
    if mapping and _job_values(mapping, 'labels'):
        runners = key_values(mapping, 'labels')
    resolved = combine(runners, ())
    # Keep visible labels in an unsupported expression in its missing-entry
    # diagnostic too; the separate unresolved finding still refuses the job.
    visible = [label for value in runners for label in _RUNNER_GROUP_LABEL.findall(value)]
    return list(dict.fromkeys((resolved or []) + visible)), resolved is not None


# Disk suffixes still require group membership; admitted sizes are pinned separately.
_RUNNER_GROUP_LABEL = re.compile(
    r'(?<![\w.-])(?:gke(?:-ondemand)?|gkp(?:-od)?)-\d+cpu-\d+gb-[A-Za-z0-9_]+(?:-\d+gb)?(?![\w.-])',
    re.IGNORECASE)
_REPOSITORY_ID = r'[A-Za-z0-9][A-Za-z0-9_.-]*/[A-Za-z0-9][A-Za-z0-9_.-]*'
_RUNNER_GROUP_REFERENCE = re.compile(
    r'(' + _REPOSITORY_ID + r')/\.github/workflows/([A-Za-z0-9_][A-Za-z0-9_.-]*\.yml)@([^\s@]+)')


def runner_allowlist_findings(workflows: dict[str, str], mirror_text: str | None,
                              repository: str, *, mirror_file: str = RUNNER_ALLOWLIST_FILE,
                              label_prefix: str | None = None) -> list[str]:
    """Bind every GKE/GKP job's own workflow reference to the committed mirror."""
    mirror = mirror_file
    if not re.fullmatch(_REPOSITORY_ID, repository):
        return [f'{mirror}: cannot derive repository identity (expected owner/repo)']
    if mirror_text is None:
        return [f'{mirror}: mirror file is missing']
    findings = []
    lines = [line for line in mirror_text.splitlines()
             if line.strip() and not line.lstrip().startswith('#')]
    entries: dict[str, str] = {}
    seen = set()
    for line in lines:
        if line in seen:
            findings.append(f'{mirror}: duplicate mirror line "{line}"')
        seen.add(line)
        match = _RUNNER_GROUP_REFERENCE.fullmatch(line)
        if not match:
            findings.append(f'{mirror}: malformed mirror line "{line}"')
            continue
        owner_repo, name, ref = match.groups()
        if ref != 'refs/heads/main':
            findings.append(f'{mirror}: ref must be refs/heads/main: "{line}"')
            continue
        if owner_repo != repository:
            findings.append(f'{mirror}: line is for another repository "{line}"')
            continue
        entries[line] = name
    if lines != sorted(lines):
        findings.append(f'{mirror}: mirror entries must be sorted')
    labels_by_file: dict[str, set[str]] = {}
    unresolved_files: set[str] = set()
    for name, workflow in sorted(workflows.items()):
        workflow = _universal_newlines(workflow)
        labels: set[str] = set()
        if _unparsed(workflow):
            findings.append(f'{name}: cannot parse jobs for runner allowlist')
            unresolved_files.add(name)
        for job, body in _jobs(workflow).items():
            values, resolved = _resolved_runner_values(workflow, body)
            labels.update(label for value in values for label in _RUNNER_GROUP_LABEL.findall(value)
                          if label_prefix is None or label.lower().startswith(label_prefix))
            if not resolved:
                unresolved_files.add(name)
                findings.append(f'{name}: job {job} runs-on cannot be resolved from literal '
                                'labels, env or a static matrix')
        labels_by_file[name] = labels
        reference = f'{repository}/.github/workflows/{name}@refs/heads/main'
        if reference not in entries:
            findings.extend(f'{name}: label "{label}" requires mirror line "{reference}"; '
                            'the org runner group must contain it before merge'
                            for label in sorted(labels))
    for reference, name in sorted(entries.items()):
        if name not in workflows:
            findings.append(f'advisory: {name}: mirror line "{reference}" names a missing workflow file')
        elif not labels_by_file.get(name) and name not in unresolved_files:
            findings.append(f'advisory: {name}: mirror line "{reference}" has no gke/gkp job')
    return findings


def _input_condition_skips(body: str, inputs: dict[str, str]) -> bool:
    """Prune only a provably false literal input comparison in an AND condition."""
    conditions = _job_values(body, 'if')
    if len(conditions) != 1:
        return False
    condition = conditions[0].removeprefix('${{').removesuffix('}}').strip()
    match = re.fullmatch(
        r"""inputs\.([A-Za-z_]\w*)\s*(==|!=)\s*['"]([^'"]+)['"](?:\s*&&[^|]+)?""",
        condition)
    if not match or match.group(1) not in inputs:
        return False
    equal = inputs[match.group(1)] == match.group(3)
    return not equal if match.group(2) == '==' else equal


def _gke_cap_findings(workflows: dict[str, str]) -> list[str]:
    """Refuse credentials through GKE calls and count one post CI run's instances."""
    findings = []
    counts: dict[str, int] = {}
    workflow_jobs = {name: _jobs(workflow) for name, workflow in workflows.items()}
    calls = {(name, job): [value.removeprefix('./.github/workflows/')
                          for value in _job_values(body, 'uses')
                          if value.startswith('./.github/workflows/')]
             for name, jobs in workflow_jobs.items() for job, body in jobs.items()}
    # Only a literal gke-* route is GKE; the native profile matrix is hosted.
    gke_workflows = {name for name, jobs in workflow_jobs.items()
                     if any(_GKE_ROUTE.search(' '.join(_job_values(body, 'runs-on')))
                            for job, body in jobs.items())}
    # Credentials follow all calls, independent of input conditions or matrix rows.
    while True:
        callers = {name for (name, _), callees in calls.items()
                   if any(callee in gke_workflows for callee in callees)}
        if callers <= gke_workflows:
            break
        gke_workflows.update(callers)
    for (name, job), callees in calls.items():
        if any(callee in gke_workflows for callee in callees):
            workflow, body = workflows[name], workflow_jobs[name][job]
            permissions = _job_values(workflow, 'permissions') + _job_values(body, 'permissions')
            if (_holds_credentials(workflow, body)
                    or any(re.search(r'\bid-token\b', value) for value in permissions)):
                findings.append(f'{name} job {job} must not expose credentials on GKE')

    def visit(name: str, inputs: dict[str, str], multiplier: int, stack: tuple[str, ...]) -> None:
        if name in stack:
            findings.append(f'{name} must not recurse through reusable workflows for the GKE cap')
            return
        for job, body in workflow_jobs.get(name, {}).items():
            if _input_condition_skips(body, inputs):
                continue
            runners = ' '.join(_job_values(body, 'runs-on'))
            labels = [label.lower() for label in _GKE_ROUTE.findall(runners)
                      if label.lower() != 'gke-runners']
            callees = calls[(name, job)]
            if not labels and not callees:
                continue
            rows = _matrix_rows(body)
            if rows is None:
                findings.append(f'{name} job {job} must use a readable static matrix for the GKE cap')
                continue
            instances = multiplier * len(rows)
            for label in set(labels):
                counts[label] = counts.get(label, 0) + instances
            arguments = '\n'.join(_job_block(body, 'with')[1:])
            keys = re.findall(r'^\s+([A-Za-z_]\w*):', arguments, re.MULTILINE)
            passed = {key: values[0] for key in keys
                      if len(values := _job_values(arguments, key)) == 1
                      and '${{' not in values[0]}
            for callee in callees:
                visit(callee, passed, instances, (*stack, name))

    if 'ci-post.yml' in workflows:
        visit('ci-post.yml', {}, 1, ())
    findings.extend(f'ci-post.yml GKE label {label} expands to {count} jobs; cap is 8'
                    for label, count in sorted(counts.items()) if count > 8)
    return findings


def mac_parity_workflow_findings(workflow: str) -> list[str]:
    """The play of the corpus: both systems, four parts, read only, no secret but its read key.

    runner_findings has taken out the one step that may name the key (without_corpus_key)."""
    findings = []
    jobs = _jobs(workflow)
    if _job_block(jobs.get('play', ''), 'strategy') != _code(MAC_PARITY_STRATEGY):
        findings.append(f'{MAC_PARITY_WORKFLOW} play must run four parts on {HOSTED_MAC_RUNNER} '
                        f'and on {HOSTED_X86_RUNNER}')
    if (_job_values(workflow, 'permissions') != ['contents: read']
            or any(_job_values(body, 'permissions') not in ([], ['contents: read'])
                   for body in jobs.values())):
        findings.append(f'{MAC_PARITY_WORKFLOW} must only read the repository')
    if re.search(r'\bsecrets\b', '\n'.join(_code(workflow))):
        findings.append(f'{MAC_PARITY_WORKFLOW} must use no secret but the read key of the corpus, '
                        'in the checkout step of play')
    return findings


def runner_findings(workflows: dict[str, str]) -> list[str]:
    """Enforce event-derived fleets, release forms and command/core pins."""
    workflows = {name: without_corpus_key(name, workflow) for name, workflow in workflows.items()}
    findings = workflow_fleet_findings(workflows) + _gke_cap_findings(workflows)
    routes = workflow_event_routes(workflows)
    for name, workflow in workflows.items():
        code = '\n'.join(re.sub(r'\s+#.*$', '', line) for line in _code(workflow))
        if 'pull_request' in routes[name] and (_GKE_ROUTE.search(code) or _GKP_ROUTE.search(code)):
            findings.append(f'{name} is reachable from pull_request and must not contain GKE routing')
        if _RETIRED_VM_LABEL.search(code):
            findings.append(f'{name} must not name retired GCP main/post runner labels')
        if _LARGER_RUNNER_KEY.search(code):
            findings.append(f'{name} must not define a larger_runner key; use the GCP fleet or hosted exceptions')
        jobs = _jobs(workflow)
        split_release_form = name == 'release.yml' and _release_split_requested(jobs)
        arm_variant = _gke_pr_arm_variant(name, jobs)
        corpus_variant = _gke_pr_corpus_variant(name, jobs)
        timed = GKE_PR_ARM_JOB_COMMANDS if arm_variant else JOB_COMMANDS.get(name, {})
        gke_pins = GKE_PR_ARM_JOB_LABELS if arm_variant else GKE_JOB_RUNNERS.get(name, {})
        if corpus_variant:
            timed = {**timed, **GKE_PR_CORPUS_JOB_COMMANDS}
            gke_pins = {**gke_pins, **GKE_PR_CORPUS_JOB_LABELS}
        gkp_pins = GKP_JOB_RUNNERS.get(name, {})
        hosted_pins = HOSTED_JOB_RUNNERS.get(name, {})
        hosted_release_pins = HOSTED_RELEASE_JOB_RUNNERS.get(name, {})
        if arm_variant or corpus_variant:
            hosted_pins = {**hosted_pins, **gke_pins}
        fixed_hosted = {job: label for job, label in hosted_pins.items()
                        if label in (HOSTED_X86_RUNNER, HOSTED_MAC_RUNNER)
                        or name in ('gke-pr.yml', MAC_PARITY_WORKFLOW)
                        or (routes[name] & POST_EVENTS and 'pull_request' not in routes[name])}
        if _LARGER_RUNNER_LABEL.search(code):
            findings.append(f'{name} must not use larger-runner labels; use the GCP fleet or hosted exceptions')
        fixed_release = (_split_release_runners(jobs) if split_release_form
                         else RELEASE_JOB_RUNNERS.get(name, {}))
        event_runner = POST_RUNNER if routes[name] & POST_EVENTS else PR_RUNNER
        pinned = {job: event_runner for job in timed}
        pinned.update(fixed_hosted)
        pinned.update(fixed_release)
        if (fixed_release and name != 'promote-baseline.yml'
                and _events(workflow) != {'workflow_dispatch'}):
            findings.append(f'{name} must retain workflow_dispatch only for protected release jobs')
        if name == 'release.yml':
            findings += release_credential_findings(workflow, name)
            release_runner = _job_values(jobs.get('release', ''), 'runs-on',
                                         unquote=False)
            notify_runner = _job_values(jobs.get('notify-hub', ''), 'runs-on',
                                        unquote=False)
            if release_runner and notify_runner:
                release_hosted = release_runner == [HOSTED_X86_RUNNER]
                notify_hosted = notify_runner == [HOSTED_X86_RUNNER]
                if release_hosted != notify_hosted:
                    findings.append(
                        'release.yml release and notify-hub must use the same '
                        'hosted or isolated runner form')
            hosted_release_form = (
                release_runner == [HOSTED_X86_RUNNER]
                and notify_runner == [HOSTED_X86_RUNNER])
        else:
            hosted_release_form = False
        if (name == 'promote-baseline.yml'
                and _events(workflow) != {'push', 'workflow_dispatch'}):
            findings.append(f'{name} must retain push and workflow_dispatch '
                            'only for protected baseline promotion')
        if name == 'promote-baseline.yml':
            on_body = '\n'.join(_job_block(workflow, 'on')[1:])
            if _job_values(on_body, 'push') != ['branches: [main]']:
                findings.append(f'{name} must restrict push to exactly branches: [main]')
        release_events = ({'push', 'workflow_dispatch'}
                          if name == 'promote-baseline.yml' else {'workflow_dispatch'})
        if fixed_release and not routes[name] <= release_events:
            findings.append(f'{name} must not admit untrusted caller events to isolated release jobs')
        if _unparsed(workflow):
            findings.append(f'{name} has jobs lines the runner contract cannot read')
        findings += [f'{name} is missing job {job}' for job in pinned
                     if job not in jobs]
        for job, body in jobs.items():
            runs_on, uses = _job_values(body, 'runs-on'), _job_values(body, 'uses')
            strict_prebuilt = name == 'release.yml' and job in (
                'prebuilt', 'prebuilt-x86', 'prebuilt-arm', 'upload',
                *(extra for runners in SPLIT_RELEASE_EXTRA_JOB_RUNNERS.values() for extra in runners))
            gke_pin = gke_pins.get(job)
            resolved_runners, _ = _resolved_runner_values(workflow, body)
            has_gke = bool(_GKE_ROUTE.search(' '.join(runs_on + resolved_runners)))
            has_gkp = bool(_GKP_ROUTE.search(' '.join(runs_on + resolved_runners)))
            gkp_pin = gkp_pins.get(job)
            raw_runners = _job_values(body, 'runs-on', unquote=False)
            if has_gkp:
                release_matrix = (name, job) == ('release.yml', 'prebuilt')
                exact = (raw_runners == [HOSTED_MATRIX_RUNNER]
                         and _job_block(body, 'strategy') == _code(RELEASE_STRATEGY)
                         if release_matrix else raw_runners == [gkp_pin])
                if not release_matrix and (len(raw_runners) != 1
                                           or not _GKP_SCALE_LABEL.fullmatch(raw_runners[0])):
                    findings.append(f'{name} job {job} must use a bare scalar protected GKE scale-set name')
                if not gkp_pin or not exact:
                    findings.append(f'{name} job {job} may use protected GKE routing '
                                    'only at its exact pinned job and label')
                if _job_values(body, 'container'):
                    findings.append(f'{name} job {job} must not declare a job container on protected GKE')
                if _job_values(body, 'services'):
                    findings.append(f'{name} job {job} must not declare job services on protected GKE')
            protected_environment = GKP_JOB_ENVIRONMENTS.get(name, {}).get(job)
            if protected_environment and _job_values(body, 'environment') != [protected_environment]:
                findings.append(f'{name} job {job} must use environment {protected_environment} '
                                'on its protected release job')
            if protected_environment:
                # The release App credential stays on the runner itself: the protected
                # scale-set route refused these, and the hosted pin must not drop that.
                if _job_values(body, 'container'):
                    findings.append(f'{name} job {job} must not declare a job container '
                                    'on its protected release job')
                if _job_values(body, 'services'):
                    findings.append(f'{name} job {job} must not declare job services '
                                    'on its protected release job')
            native_matrix = _native_runner_matrix(name, job, body)
            if gke_pin == GKE_MATRIX_RUNNER and not native_matrix:
                findings.append(f'{name} job {job} must keep exactly '
                                'the pinned native profile runner matrix')
            if has_gke and not native_matrix and (
                    len(raw_runners) != 1 or not _GKE_SCALE_LABEL.fullmatch(raw_runners[0])):
                findings.append(f'{name} job {job} must use a bare scalar GKE scale-set name')
            if has_gke and runs_on != [gke_pin]:
                findings.append(f'{name} job {job} may use GKE routing only at its exact pinned job and label')
            if has_gke and _job_values(body, 'container'):
                findings.append(f'{name} job {job} must not declare a job container on GKE')
            if has_gke and _job_values(body, 'services'):
                findings.append(f'{name} job {job} must not declare job services on GKE')
            if has_gke:
                permissions = _effective_permissions(workflow, body)
                if (_holds_credentials(workflow, body, effective_permissions=True,
                                       strict=strict_prebuilt)
                        or any(re.search(r'\bid-token\b', value) for value in permissions)):
                    findings.append(f'{name} job {job} must not expose credentials on GKE')
            runner_text = ' '.join(runs_on + _job_block(body, 'strategy'))
            if _RELEASE_POOL_LABEL.search(runner_text) and job not in fixed_release:
                # No flat-peak.yml exception: event reachability alone cannot
                # establish a release-only caller, and no such job is pinned.
                findings.append(f'{name} job {job} may use release pool labels '
                                'only in a pinned isolated release job')
            if any(not value.startswith('./.github/workflows/') for value in uses):
                findings.append(f'{name} job {job} calls a workflow the runner contract '
                                'cannot see; call one under ./.github/workflows/')
            # Only an exact admitted GKE pin may use effective token scopes.
            # Other jobs retain the conservative workflow-plus-job credential check.
            exact_gke_runner = bool(gke_pin and job in fixed_hosted and raw_runners == [gke_pin])
            credentials = _holds_credentials(
                workflow, body, effective_permissions=exact_gke_runner,
                strict=strict_prebuilt)
            if job not in pinned:
                if pinned and runs_on:
                    findings.append(f'{name} job {job} needs a pinned runner and time limit')
                if uses and not runs_on:
                    if credentials:
                        findings.append(f'{name} job {job} must prove credential-bearing '
                                        'reusable workflow calls stay hosted')
                    continue
                if len(runs_on) != 1:
                    findings.append(f'{name} job {job} has a runs-on the runner contract '
                                    'cannot read')
                    continue
            hosted_platform = (len(runs_on) == 1 and
                               bool(re.fullmatch(r'ubuntu-(?:\d{2}\.\d{2}|latest)-arm', runs_on[0])))
            if job in fixed_release:
                # A quoted JSON scalar does not select a YAML label array.
                # The probe workflow pin below compares nonblank lines after
                # removing comment-only lines; the runner label is exact.
                actual = _job_values(body, 'runs-on', unquote=False)
                expected = [fixed_release[job]]
                hosted_expected = hosted_release_pins.get(job)
                hosted = hosted_release_form and hosted_expected is not None and actual == [hosted_expected]
                if actual != expected and not hosted:
                    # The probe and promotion jobs run on the hosted image; the
                    # legacy release jobs keep their isolated GKP labels. The
                    # hosted release form has its own exact standard pin.
                    suffix = (' (hosted)' if fixed_release[job] in (
                                  *STANDARD_RUNNERS, HOSTED_MAC_RUNNER, PREBUILT_LIVE_RUNNER)
                              else ' (isolated release)')
                    findings.append(f'{name} job {job} must run on {fixed_release[job]}{suffix}')
                environments = _job_values(workflow, 'env') + _job_values(body, 'env')
                if any(re.search(r'\bPF_CI_LABELS["\']?\s*:', value) for value in environments):
                    route = 'a hosted release job' if hosted else 'an isolated release job'
                    findings.append(f'{name} job {job} must not set PF_CI_LABELS on {route}')
            elif gkp_pin and job in fixed_hosted:
                if raw_runners != [gkp_pin]:
                    findings.append(f'{name} job {job} must run on {gkp_pin}')
                environments = _job_values(workflow, 'env') + _job_values(body, 'env')
                if any(re.search(r'\bPF_CI_LABELS["\']?\s*:', value) for value in environments):
                    findings.append(f'{name} job {job} must not set PF_CI_LABELS on a gated docs job')
            elif gke_pin and job in fixed_hosted:
                if _job_values(body, 'runs-on', unquote=False) != [gke_pin]:
                    findings.append(f'{name} job {job} must run on {gke_pin}')
                # The verification, guard and aggregate jobs hold no production
                # credentials; the pin is the hosted image, not a credential exemption.
                # Any id-token mention in the effective scopes stays refused, as it
                # was for these jobs before the hosted migration.
                if credentials or any(re.search(r'\bid-token\b', value)
                                      for value in _effective_permissions(workflow, body)):
                    findings.append(f'{name} job {job} must not expose credentials '
                                    'on a pinned verification job')
                # The pinned image is the environment under test: no job container
                # or service may replace it (the old GKE rule, kept for the hosted pin).
                if _job_values(body, 'container'):
                    findings.append(f'{name} job {job} must not declare a job container '
                                    'on a pinned verification job')
                if _job_values(body, 'services'):
                    findings.append(f'{name} job {job} must not declare job services '
                                    'on a pinned verification job')
                if (name == 'native-live.yml'
                        or name == 'promote-baseline.yml'
                        or name == 'ci-post.yml' and job not in (
                            'preflight', 'changes', 'build-gate')):
                    environments = _job_values(workflow, 'env') + _job_values(body, 'env')
                    if any(re.search(r'\bPF_CI_LABELS["\']?\s*:', value) for value in environments):
                        findings.append(f'{name} job {job} must not set PF_CI_LABELS '
                                        'on a pinned verification job')
            elif (job in fixed_hosted
                  or (credentials and (name, job) != ('docs-post.yml', 'build'))
                  or (job not in pinned and hosted_platform)):
                # Exact hosted pins retain their credential/metadata checks.
                if job in fixed_hosted:
                    hosted_ok = runs_on == [fixed_hosted[job]]
                    if not hosted_ok:
                        findings.append(f'{name} job {job} must run on {fixed_hosted[job]} (hosted)')
                else:
                    hosted_ok = (len(runs_on) == 1 and
                                 (runs_on[0] in STANDARD_RUNNERS or hosted_platform))
                if credentials and not hosted_ok:
                    findings.append(f'{name} job {job} must keep production credentials '
                                    'on a hosted standard runner')
                environments = ([] if name in ('ci.yml', 'ci-post.yml') and job in ('changes', 'build-gate')
                                else _job_values(workflow, 'env') + _job_values(body, 'env'))
                if any(re.search(r'\bPF_CI_LABELS["\']?\s*:', value) for value in environments):
                    findings.append(f'{name} job {job} must not set PF_CI_LABELS on a hosted job')
            else:
                runner = pinned.get(job, POST_RUNNER if routes[name] & POST_EVENTS else PR_RUNNER)
                expected_runner = _runner_value(' '.join(runner.split()))
                # A quoted JSON-looking scalar is a runner label, not a YAML
                # array. Only the matrix's explicit fromJSON decodes a string.
                actual_runners = (_job_values(body, 'runs-on', unquote=False)
                                  if isinstance(expected_runner, list) else runs_on)
                if [_runner_value(value) for value in actual_runners] != [expected_runner]:
                    findings.append(f'{name} job {job} must run on {runner}')
                # Keep docs' existing ban on routing metadata after moving
                # its deployment from hosted runners to its pinned GCP job.
                if name in ('docs.yml', 'docs-post.yml') and job == 'build':
                    environments = _job_values(workflow, 'env') + _job_values(body, 'env')
                    if any(re.search(r'\bPF_CI_LABELS["\']?\s*:', value) for value in environments):
                        findings.append(f'{name} job {job} must not set PF_CI_LABELS '
                                        'on a gated docs job')
                # Legacy PF_CI_LABELS metadata never selects the GCP fleet.
                # Event reachability and literal runs-on arrays bind routing.
            # A release/docs job name alone cannot exempt a different runner.
            # The artifact matrix is not a literal protected-runner exemption.
            exact_protected_runner = bool(gkp_pin and pinned.get(job) == gkp_pin
                                          and raw_runners == [gkp_pin])
            standard_hosted = (len(runs_on) == 1
                               and (runs_on[0] in STANDARD_RUNNERS or hosted_platform))
            if credentials and not exact_protected_runner and not standard_hosted:
                finding = (f'{name} job {job} must keep production credentials '
                           'on a hosted standard runner')
                if finding not in findings:
                    findings.append(finding)
            if job not in timed:
                continue
            command = timed[job]
            if (_job_values(body, 'timeout-minutes')
                    or any(_step_values(step, 'timeout-minutes')
                           or _key_value(step.splitlines()[0].lstrip()[2:],
                                         'timeout-minutes') is not None
                           for step in _steps(body))):
                findings.append(f'{name} job {job} must declare no timeout-minutes (owner #827)')
            # Keep parallelism tied to the runner's available cores.
            if not _sized(_counted_text(body), command):
                findings.append(f'{name} job {job} must size its parallelism to the runner')
    # ci-post's smoke jobs (every CI round fits 15 minutes): Release and Debug
    # on each hosted platform, one fixed-label job per platform.
    if 'ci-post.yml' in workflows:
        jobs = _jobs(workflows['ci-post.yml'])
        for job, (platform, _machine) in SMOKE_JOBS.items():
            body = jobs.get(job, '')
            if _job_block(body, 'strategy') != _code(SMOKE_STRATEGY):
                findings.append(f'ci-post.yml {job} must select exactly Release and Debug on {platform}')
            display = 'build (' + platform + ', ${{ matrix.build_type }})'
            if _job_values(body, 'name') != [display]:
                findings.append(f'ci-post.yml {job} legs must keep their names: {display}')
    if 'prebuilt-hosted-diagnostic.yml' in workflows:
        findings += prebuilt_hosted_diagnostic_findings(workflows['prebuilt-hosted-diagnostic.yml'])
    if MAC_PARITY_WORKFLOW in workflows:
        findings += mac_parity_workflow_findings(workflows[MAC_PARITY_WORKFLOW])
    if 'release.yml' in workflows:
        prebuilt = _jobs(workflows['release.yml']).get('prebuilt', '')
        if not _release_split_requested(_jobs(workflows['release.yml'])):
            if (len(_job_values(prebuilt, 'strategy')) != 1
                    or _job_block(prebuilt, 'strategy') != _code(RELEASE_STRATEGY)):
                findings.append('release.yml prebuilt must use exactly the isolated Linux x64 '
                                'and hosted ARM matrix')
            prebuilt_steps = _steps(prebuilt)
            install = _step_named(prebuilt_steps, '      - name: Install Eigen3 (Linux)')
            eigen = _step_named(prebuilt_steps,
                                '      - name: Assert Eigen3 3.4.0 on the protected Linux x86_64 slice')
            configure = _step_named(prebuilt_steps, '      - name: Configure')
            if (not configure or _code(install) != _code(RELEASE_EIGEN_INSTALL_STEP)
                    or _code(eigen) != _code(RELEASE_EIGEN_ASSERT_STEP)
                    or not (prebuilt_steps.index(install) < prebuilt_steps.index(eigen)
                            < prebuilt_steps.index(configure))):
                findings.append('release.yml prebuilt must install Eigen and assert exactly 3.4.0 '
                                'before configuring')
        findings += release_prebuilt_workflow_findings(workflows['release.yml'])
        if any(re.search(r'macos|darwin|CMAKE_OSX_', '\n'.join(_code(step)), re.IGNORECASE)
               for step in _steps(prebuilt)):
            findings.append('release.yml prebuilt must not contain macOS build steps')
        # The workflow's only fan-out is notify-hub's dispatch to the release
        # hub; a rehearsal must never reach it (owner, the 1.6.2 dry cut: the
        # hub's receivers are disabled, so a real dispatch would be lost).
        notify = _jobs(workflows['release.yml']).get('notify-hub', '')
        if _job_values(notify, 'if') != ['${{ !inputs.dry_run }}']:
            findings.append('release.yml job notify-hub must carry '
                            'if: ${{ !inputs.dry_run }} so a dry run dispatches nothing')
        # The guard reads a dispatch input: a workflow that dropped or
        # retyped that declaration would not be the one this contract pins.
        dispatch = workflows['release.yml'].split('\n  workflow_dispatch:\n', 1)
        dispatch = dispatch[1].split('\npermissions:', 1)[0] if len(dispatch) == 2 else ''
        lines = dispatch.split('\n')
        start = next((index for index, line in enumerate(lines) if line == '      dry_run:'), None)
        block = []
        for follow in (lines[start + 1:] if start is not None else []):
            if follow.strip() and _indent(follow) <= 6:
                break
            block.append(follow)
        if not any(line.strip() == 'type: boolean' for line in block):
            findings.append('release.yml must declare dry_run as a boolean dispatch input')
    return findings


def _steps(text: str, depth: int = 6) -> list[str]:
    """Step blocks at one known depth; never match a nested shell/YAML value."""
    lines = text.splitlines()
    result = []
    for index, line in enumerate(lines):
        if not line.startswith(' ' * depth + '- '):
            continue
        block = [line]
        for follow in lines[index + 1:]:
            if follow.strip() and _indent(follow) <= depth:
                break
            block.append(follow)
        result.append('\n'.join(block))
    return result


def _step_named(steps: list[str], marker: str) -> str:
    matches = [step for step in steps if marker in _code(step)]
    # Duplicate ids/names cannot satisfy a contract by hiding a second step.
    return matches[0] if len(matches) == 1 else ''


def _step_values(step: str, key: str) -> list[str]:
    # Keep a leading uses:/run: key on unnamed steps at the other keys' depth.
    return _job_values(re.sub(r'^( *)- ', r'\1  ', step, count=1), key)


def _step_block(step: str, key: str) -> list[str]:
    return _job_block(re.sub(r'^( *)- ', r'\1  ', step, count=1), key)


def _normalized_verify_command(value: str) -> str:
    """Compare verifier arguments after harmless YAML and shell respellings."""
    value = re.sub(r'^[|>][+-]?(?:\s+|$)', '', value)
    value = re.sub(r'\\\s+', ' ', value)
    value = value.replace('--jobs=', '--jobs ').replace('--ctest-shard=', '--ctest-shard ')
    return ' '.join(value.split())


def _verify_step_commands(step: str) -> list[str]:
    """Read direct commands and the existing action wrapper's command input."""
    values = (_step_values(step, 'run')
              + _job_values('\n'.join(_step_block(step, 'with')[1:]), 'command'))
    return [_normalized_verify_command(value) for value in values]


def _compiler_cache_restore_with(step: str) -> list[str]:
    """Literal content hashes keep the same cache partition across shards."""
    return [_LITERAL_CACHE_HASH.sub('', line) if _key_value(line, 'key') is not None else line
            for line in _step_block(step, 'with')]


# The release build installs Eigen and refuses any version other than 3.4.0.
RELEASE_EIGEN_INSTALL_STEP = r'''      - name: Install Eigen3 (Linux)
        if: runner.os == 'Linux'
        run: |
          sudo apt-get update
          sudo apt-get install -y libeigen3-dev
'''

RELEASE_EIGEN_ASSERT_STEP = r'''      - name: Assert Eigen3 3.4.0 on the protected Linux x86_64 slice
        if: runner.os == 'Linux' && matrix.triple == 'linux-x86_64'
        run: |
          set -euo pipefail
          hdr=""
          for p in /usr/include/eigen3/Eigen/Core /usr/local/include/eigen3/Eigen/Core; do
            if [ -f "$p" ]; then hdr="$p"; break; fi
          done
          if [ -z "$hdr" ]; then
            echo "::error::Eigen3 headers not found on the protected GKE runner"
            exit 1
          fi
          macros="$(dirname "$hdr")/src/Core/util/Macros.h"
          grep -Eq '^#define EIGEN_WORLD_VERSION[[:space:]]+3[[:space:]]*$' "$macros"
          grep -Eq '^#define EIGEN_MAJOR_VERSION[[:space:]]+4[[:space:]]*$' "$macros"
          grep -Eq '^#define EIGEN_MINOR_VERSION[[:space:]]+0[[:space:]]*$' "$macros"
          echo "Eigen3 3.4.0 present at $(dirname "$(dirname "$hdr")")"
'''

# The legacy isolated form retains this exact step list. The hosted form below
# replaces only the glibc check with the reviewed released-archive comparison;
# both lists remain closed to extra or reordered steps.
RELEASE_PREBUILT_LEGACY_STEPS = r'''
      # A dry run has no tag yet: it builds the dispatched commit.
      - name: Checkout release commit
        uses: actions/checkout@11d5960a326750d5838078e36cf38b85af677262 # v4.4.0
        with:
          ref: ${{ inputs.dry_run && github.sha || needs.release.outputs.sha }}
          fetch-depth: 0   # the version helper still observes the git sha
          persist-credentials: false

      - name: Assert tag still names the emitted release commit
        if: ${{ !inputs.dry_run }}
        env:
          TAG: ${{ needs.release.outputs.tag }}
          SHA: ${{ needs.release.outputs.sha }}
        run: |
          set -euo pipefail
          if [[ ! "${SHA}" =~ ^[0-9a-f]{40}$ ]]; then
            echo "::error::invalid emitted release sha: ${SHA}" >&2
            exit 1
          fi
          test "$(git rev-parse "refs/tags/${TAG}^{commit}")" = "${SHA}"

      - name: Write the dry run's VERSION
        if: ${{ inputs.dry_run }}
        env:
          NEXT: ${{ needs.release.outputs.version }}
        run: printf '%s\n' "${NEXT}" > VERSION

      # The x86_64 build uses only the preloaded immutable Bookworm toolchain.
      - name: Build x86_64 in preloaded Bookworm
        if: matrix.triple == 'linux-x86_64'
        env:
          ENGINE_TOOLCHAIN_IMAGE: ${{ vars.ENGINE_TOOLCHAIN_IMAGE }}
          SOURCE_SHA: ${{ inputs.dry_run && github.sha || needs.release.outputs.sha }}
          NEXT: ${{ needs.release.outputs.version }}
          TAG: ${{ needs.release.outputs.tag }}
          DRY_RUN: ${{ inputs.dry_run }}
        run: |
          bash scripts/build_prebuilt_bookworm.sh \
            "${GITHUB_WORKSPACE}" "${RUNNER_TEMP}" "${SOURCE_SHA}" "${NEXT}" "${TAG}" "${DRY_RUN}"

      - name: Install Eigen3 (Linux)
        if: runner.os == 'Linux'
        run: |
          sudo apt-get update
          sudo apt-get install -y libeigen3-dev

      - name: Assert Eigen3 3.4.0 on the protected Linux x86_64 slice
        if: runner.os == 'Linux' && matrix.triple == 'linux-x86_64'
        run: |
          set -euo pipefail
          hdr=""
          for p in /usr/include/eigen3/Eigen/Core /usr/local/include/eigen3/Eigen/Core; do
            if [ -f "$p" ]; then hdr="$p"; break; fi
          done
          if [ -z "$hdr" ]; then
            echo "::error::Eigen3 headers not found on the protected GKE runner"
            exit 1
          fi
          macros="$(dirname "$hdr")/src/Core/util/Macros.h"
          grep -Eq '^#define EIGEN_WORLD_VERSION[[:space:]]+3[[:space:]]*$' "$macros"
          grep -Eq '^#define EIGEN_MAJOR_VERSION[[:space:]]+4[[:space:]]*$' "$macros"
          grep -Eq '^#define EIGEN_MINOR_VERSION[[:space:]]+0[[:space:]]*$' "$macros"
          echo "Eigen3 3.4.0 present at $(dirname "$(dirname "$hdr")")"

      # The ARM build checks the exact Eigen headers that CMake will consume.
      - name: Assert Eigen3 3.4.0 on ARM
        if: runner.os == 'Linux' && matrix.triple == 'linux-aarch64'
        run: |
          set -euo pipefail
          macros=/usr/include/eigen3/Eigen/src/Core/util/Macros.h
          grep -Eq '^#define EIGEN_WORLD_VERSION[[:space:]]+3[[:space:]]*$' "${macros}"
          grep -Eq '^#define EIGEN_MAJOR_VERSION[[:space:]]+4[[:space:]]*$' "${macros}"
          grep -Eq '^#define EIGEN_MINOR_VERSION[[:space:]]+0[[:space:]]*$' "${macros}"

      - name: Configure
        if: matrix.triple == 'linux-aarch64'
        env:
          TAG:         ${{ needs.release.outputs.tag }}
          TRIPLE:      ${{ matrix.triple }}
        run: |
          set -euo pipefail
          stage="stage/pineforge-${TAG}-${TRIPLE}"
          echo "STAGE_DIR=${stage}" >> "$GITHUB_ENV"
          # FILE: the version identity is the VERSION file exactly, -rc.N
          # included, however the checkout's tags describe it; a dry run's
          # VERSION has no tag at all.
          cmake -B build \
            -DCMAKE_BUILD_TYPE=Release \
            -DEigen3_DIR:PATH=/usr/share/eigen3/cmake \
            -DFETCHCONTENT_FULLY_DISCONNECTED=ON \
            -DPINEFORGE_BUILD_TESTS=OFF \
            -DPINEFORGE_BUILD_TUTORIAL=OFF \
            -DPINEFORGE_VERSION_SOURCE=FILE \
            -DCMAKE_INSTALL_PREFIX="${PWD}/${stage}"
          grep -Fx 'Eigen3_DIR:PATH=/usr/share/eigen3/cmake' build/CMakeCache.txt

      - name: Build
        if: matrix.triple == 'linux-aarch64'
        run: cmake --build build -j 4

      - name: Install to staging
        if: matrix.triple == 'linux-aarch64'
        run: cmake --install build

      # The generated version.h and the CMake package files must carry the
      # full version, -rc.N included, and its numeric X.Y.Z.
      - name: Verify the staged version
        env:
          NEXT: ${{ needs.release.outputs.version }}
        run: |
          python3 scripts/release_version.py check-install \
            --prefix "${STAGE_DIR}" --expect "${NEXT}"

      # Both dry-run and publication inspect every installed .a/.so/.so.*.
      # Keep raw checker output and its actual exit status, including setup errors.
      - name: Check every staged library's glibc floor
        env:
          TRIPLE: ${{ matrix.triple }}
        run: |
          set -euo pipefail
          log="${RUNNER_TEMP}/prebuilt-glibc-${TRIPLE}"
          mkdir -p "${log}"
          if python3 scripts/check_prebuilt_glibc.py "${STAGE_DIR}" > "${log}/stdout.jsonl" 2> "${log}/stderr.txt"; then
            checker_rc=0
          else checker_rc=$?; fi
          printf '%s\n' "${checker_rc}" > "${log}/exitcode.txt"
          cat "${log}/stdout.jsonl"
          cat "${log}/stderr.txt" >&2
          exit "${checker_rc}"

      - name: Bundle docs into tarball root
        run: |
          set -euo pipefail
          cp LICENSE NOTICE VERSION "${STAGE_DIR}/"

      - name: Pack tarball + sha256
        id: pack
        env:
          TAG:    ${{ needs.release.outputs.tag }}
          TRIPLE: ${{ matrix.triple }}
        run: |
          set -euo pipefail
          base="pineforge-${TAG}-${TRIPLE}"
          tarball="${base}.tar.gz"
          tar -czf "${tarball}" -C "$(dirname "${STAGE_DIR}")" "${base}"
          sha256sum "${tarball}" > "${tarball}.sha256"
          echo "tarball=${tarball}"           >> "$GITHUB_OUTPUT"
          echo "sha256=${tarball}.sha256"     >> "$GITHUB_OUTPUT"

      # The x86_64 release path must consume the bytes it is about to upload.
      # The helper checks the sidecar, unpacks the archive, and runs the
      # existing native host against the shipped full archive in Bookworm.
      - name: Consume packed x86_64 archive
        if: matrix.triple == 'linux-x86_64'
        env:
          ENGINE_TOOLCHAIN_IMAGE: ${{ vars.ENGINE_TOOLCHAIN_IMAGE }}
          TARBALL:  ${{ steps.pack.outputs.tarball }}
          SHASUM:   ${{ steps.pack.outputs.sha256 }}
          TAG:      ${{ needs.release.outputs.tag }}
        run: |
          set -euo pipefail
          bash scripts/build_prebuilt_bookworm.sh \
            --consume "${GITHUB_WORKSPACE}" "${RUNNER_TEMP}" \
            "${TARBALL}" "${SHASUM}" "${TAG}"

      - name: Upload to release
        if: ${{ !inputs.dry_run }}
        env:
          GH_TOKEN: ${{ secrets.GITHUB_TOKEN }}
          TAG:     ${{ needs.release.outputs.tag }}
          TARBALL: ${{ steps.pack.outputs.tarball }}
          SHASUM:  ${{ steps.pack.outputs.sha256 }}
        run: |
          gh release upload "${TAG}" "${TARBALL}" "${SHASUM}" --clobber

      - name: Keep the dry run's tarball as a workflow artifact
        if: ${{ inputs.dry_run }}
        uses: actions/upload-artifact@ea165f8d65b6e75b540449e92b4886f43607fa02 # v4.6.2
        with:
          name: ${{ steps.pack.outputs.tarball }}
          path: |
            ${{ steps.pack.outputs.tarball }}
            ${{ steps.pack.outputs.sha256 }}
          retention-days: 7
'''


RELEASE_PREBUILT_LEGACY_GLIBC_STEP = r'''      # Both dry-run and publication inspect every installed .a/.so/.so.*.
      # Keep raw checker output and its actual exit status, including setup errors.
      - name: Check every staged library's glibc floor
        env:
          TRIPLE: ${{ matrix.triple }}
        run: |
          set -euo pipefail
          log="${RUNNER_TEMP}/prebuilt-glibc-${TRIPLE}"
          mkdir -p "${log}"
          if python3 scripts/check_prebuilt_glibc.py "${STAGE_DIR}" > "${log}/stdout.jsonl" 2> "${log}/stderr.txt"; then
            checker_rc=0
          else checker_rc=$?; fi
          printf '%s\n' "${checker_rc}" > "${log}/exitcode.txt"
          cat "${log}/stdout.jsonl"
          cat "${log}/stderr.txt" >&2
          exit "${checker_rc}"'''

RELEASE_PREBUILT_ARCHIVE_GLIBC_STEPS = r'''      # The glibc comparison baseline is this triple's archive from the v1.10.0
      # release: the real released bytes, pinned by sha256 and unpacked here.
      # The checker below only reads the unpacked libraries.
      - name: Fetch the v1.10.0 baseline archive for the glibc comparison
        env:
          GH_TOKEN: ${{ secrets.GITHUB_TOKEN }}
          TRIPLE: ${{ matrix.triple }}
        run: |
          set -euo pipefail
          case "${TRIPLE}" in
            linux-x86_64) digest=cb412fbae9e8ba515de41dc31026c77d6c5e309693247bee26bb93c67d3c3543 ;;
            linux-aarch64) digest=982b16da2d5f5ee7c274615895484fce36bd740052a14d59b66576dca496d7bb ;;
            *) echo "::error::no v1.10.0 baseline archive for ${TRIPLE}" >&2; exit 1 ;;
          esac
          archive="pineforge-v1.10.0-${TRIPLE}.tar.gz"
          root="${RUNNER_TEMP}/glibc-baseline-${TRIPLE}"
          mkdir "${root}" "${root}/download" "${root}/tree"
          gh release download v1.10.0 --repo "${GITHUB_REPOSITORY}" \
            --pattern "${archive}" --dir "${root}/download"
          echo "${digest}  ${root}/download/${archive}" | sha256sum -c -
          tar -xzf "${root}/download/${archive}" -C "${root}/tree" \
            --no-same-owner --no-same-permissions
          echo "BASELINE_DIR=${root}/tree" >> "${GITHUB_ENV}"

      # Both dry-run and publication inspect every installed .a/.so/.so.* and
      # compare their highest glibc tag with the baseline fetched above.
      # Keep raw checker output and its actual exit status, including setup errors.
      - name: Check every staged library's glibc floor
        env:
          TRIPLE: ${{ matrix.triple }}
        run: |
          set -euo pipefail
          log="${RUNNER_TEMP}/prebuilt-glibc-${TRIPLE}"
          mkdir -p "${log}"
          if python3 scripts/check_prebuilt_glibc.py "${STAGE_DIR}" --baseline-root "${BASELINE_DIR}" > "${log}/stdout.jsonl" 2> "${log}/stderr.txt"; then
            checker_rc=0
          else checker_rc=$?; fi
          printf '%s\n' "${checker_rc}" > "${log}/exitcode.txt"
          cat "${log}/stdout.jsonl"
          cat "${log}/stderr.txt" >&2
          exit "${checker_rc}"'''

# The new hosted release form is one exact, reviewed real-archive contract.
RELEASE_PREBUILT_STEPS = RELEASE_PREBUILT_LEGACY_STEPS.replace(
    RELEASE_PREBUILT_LEGACY_GLIBC_STEP, RELEASE_PREBUILT_ARCHIVE_GLIBC_STEPS)


# Retained Option C job templates mirror the canonical split contract below.
# Routing and credential admission use the split validators, never these templates.
RELEASE_OPTION_C_JOBS = {
    'prebuilt-x86': r'''    needs: release
    if: ${{ github.event_name == 'workflow_dispatch' && github.ref == 'refs/heads/main' && github.workflow_ref == format('pineforge-4pass/pineforge-engine/.github/workflows/release.yml@{0}', github.ref) }}
    runs-on: ubuntu-24.04
    permissions:
      contents: read
      id-token: write
    outputs:
      tarball: ${{ steps.pack.outputs.tarball }}
      sha256: ${{ steps.pack.outputs.digest }}

    steps:
      - name: Refuse an untrusted toolchain caller
        env:
          EVENT: ${{ github.event_name }}
          REF: ${{ github.ref }}
          WORKFLOW_REF: ${{ github.workflow_ref }}
        run: |
          set -euo pipefail
          [[ "${EVENT}" == workflow_dispatch ]]
          case "${REF}" in refs/heads/main) ;; *) exit 1 ;; esac
          [[ "${WORKFLOW_REF}" == "pineforge-4pass/pineforge-engine/.github/workflows/release.yml@${REF}" ]]

      - name: Checkout release commit
        uses: actions/checkout@11d5960a326750d5838078e36cf38b85af677262 # v4.4.0
        with:
          ref: ${{ inputs.dry_run && github.sha || needs.release.outputs.sha }}
          fetch-depth: 0   # the version helper still observes the git sha
          persist-credentials: false

      - name: Assert tag still names the emitted release commit
        if: ${{ !inputs.dry_run }}
        env:
          TAG: ${{ needs.release.outputs.tag }}
          SHA: ${{ needs.release.outputs.sha }}
        run: |
          set -euo pipefail
          if [[ ! "${SHA}" =~ ^[0-9a-f]{40}$ ]]; then
            echo "::error::invalid emitted release sha: ${SHA}" >&2
            exit 1
          fi
          test "$(git rev-parse "refs/tags/${TAG}^{commit}")" = "${SHA}"

      - name: Write the dry run's VERSION
        if: ${{ inputs.dry_run }}
        env:
          NEXT: ${{ needs.release.outputs.version }}
        run: printf '%s\n' "${NEXT}" > VERSION

      - name: Authenticate the dedicated toolchain reader
        id: toolchain-auth
        uses: google-github-actions/auth@7c6bc770dae815cd3e89ee6cdf493a5fab2cc093 # v3.0.0
        with:
          workload_identity_provider: projects/76767776102/locations/global/workloadIdentityPools/pineforge-github/providers/github-oidc
          service_account: engine-release-toolchainreader@gen-lang-client-0864094636.iam.gserviceaccount.com
          create_credentials_file: false
          export_environment_variables: false
          token_format: access_token

      - name: Log in to the private toolchain registry
        env:
          REGISTRY_ACCESS_TOKEN: ${{ steps.toolchain-auth.outputs.access_token }}
        run: |
          set -euo pipefail
          printf '%s' "${REGISTRY_ACCESS_TOKEN}" | docker login us-central1-docker.pkg.dev --username oauth2accesstoken --password-stdin

      - name: Pull the private pinned toolchain and record observations
        run: |
          set -euo pipefail
          test -f .github/engine-toolchain-image.txt
          test ! -L .github/engine-toolchain-image.txt
          test "$(wc -l < .github/engine-toolchain-image.txt)" -eq 1
          IFS= read -r ENGINE_TOOLCHAIN_IMAGE < .github/engine-toolchain-image.txt
          [[ "${ENGINE_TOOLCHAIN_IMAGE}" =~ ^us-central1-docker\.pkg\.dev/gen-lang-client-0864094636/engine-release-toolchains/engine-toolchain-bookworm@sha256:[0-9a-f]{64}$ ]]
          export ENGINE_TOOLCHAIN_IMAGE
          started=$(date +%s)
          if docker pull "${ENGINE_TOOLCHAIN_IMAGE}"; then pull_rc=0; else pull_rc=$?; fi
          printf 'pull_exit=%s\nelapsed_seconds=%s\n' "${pull_rc}" "$(( $(date +%s) - started ))"
          if [[ "${pull_rc}" != 0 ]]; then exit "${pull_rc}"; fi
          docker image inspect --format 'size_bytes={{.Size}}' "${ENGINE_TOOLCHAIN_IMAGE}"

      - name: Build x86_64 in pinned Bookworm
        env:
          SOURCE_SHA: ${{ inputs.dry_run && github.sha || needs.release.outputs.sha }}
          NEXT: ${{ needs.release.outputs.version }}
          TAG: ${{ needs.release.outputs.tag }}
          DRY_RUN: ${{ inputs.dry_run }}
        run: |
          set -euo pipefail
          test -f .github/engine-toolchain-image.txt
          test ! -L .github/engine-toolchain-image.txt
          test "$(wc -l < .github/engine-toolchain-image.txt)" -eq 1
          IFS= read -r ENGINE_TOOLCHAIN_IMAGE < .github/engine-toolchain-image.txt
          [[ "${ENGINE_TOOLCHAIN_IMAGE}" =~ ^us-central1-docker\.pkg\.dev/gen-lang-client-0864094636/engine-release-toolchains/engine-toolchain-bookworm@sha256:[0-9a-f]{64}$ ]]
          export ENGINE_TOOLCHAIN_IMAGE
          bash scripts/build_prebuilt_bookworm.sh \
            "${GITHUB_WORKSPACE}" "${RUNNER_TEMP}" "${SOURCE_SHA}" "${NEXT}" "${TAG}" "${DRY_RUN}"

      - name: Verify the staged version
        env:
          NEXT: ${{ needs.release.outputs.version }}
        run: |
          python3 scripts/release_version.py check-install \
            --prefix "${STAGE_DIR}" --expect "${NEXT}"

      - name: Fetch the v1.10.0 baseline archive for the glibc comparison
        env:
          GH_TOKEN: ${{ secrets.GITHUB_TOKEN }}
          TRIPLE: linux-x86_64
        run: |
          set -euo pipefail
          case "${TRIPLE}" in
            linux-x86_64) digest=cb412fbae9e8ba515de41dc31026c77d6c5e309693247bee26bb93c67d3c3543 ;;
            linux-aarch64) digest=982b16da2d5f5ee7c274615895484fce36bd740052a14d59b66576dca496d7bb ;;
            *) echo "::error::no v1.10.0 baseline archive for ${TRIPLE}" >&2; exit 1 ;;
          esac
          archive="pineforge-v1.10.0-${TRIPLE}.tar.gz"
          root="${RUNNER_TEMP}/glibc-baseline-${TRIPLE}"
          mkdir "${root}" "${root}/download" "${root}/tree"
          gh release download v1.10.0 --repo "${GITHUB_REPOSITORY}" \
            --pattern "${archive}" --dir "${root}/download"
          echo "${digest}  ${root}/download/${archive}" | sha256sum -c -
          tar -xzf "${root}/download/${archive}" -C "${root}/tree" \
            --no-same-owner --no-same-permissions
          echo "BASELINE_DIR=${root}/tree" >> "${GITHUB_ENV}"

      - name: Check every staged library's glibc floor
        env:
          TRIPLE: linux-x86_64
        run: |
          set -euo pipefail
          log="${RUNNER_TEMP}/prebuilt-glibc-${TRIPLE}"
          mkdir -p "${log}"
          if python3 scripts/check_prebuilt_glibc.py "${STAGE_DIR}" --baseline-root "${BASELINE_DIR}" > "${log}/stdout.jsonl" 2> "${log}/stderr.txt"; then
            checker_rc=0
          else checker_rc=$?; fi
          printf '%s\n' "${checker_rc}" > "${log}/exitcode.txt"
          cat "${log}/stdout.jsonl"
          cat "${log}/stderr.txt" >&2
          exit "${checker_rc}"

      - name: Bundle docs into tarball root
        run: |
          set -euo pipefail
          cp LICENSE NOTICE VERSION "${STAGE_DIR}/"

      - name: Pack tarball + sha256
        id: pack
        env:
          TAG:    ${{ needs.release.outputs.tag }}
          TRIPLE: linux-x86_64
        run: |
          set -euo pipefail
          base="pineforge-${TAG}-${TRIPLE}"
          tarball="${base}.tar.gz"
          tar -czf "${tarball}" -C "$(dirname "${STAGE_DIR}")" "${base}"
          sha256sum "${tarball}" > "${tarball}.sha256"
          digest=$(sha256sum "${tarball}")
          digest=${digest%% *}
          [[ "${digest}" =~ ^[0-9a-f]{64}$ ]]
          {
            echo "digest=${digest}"
            echo "tarball=${tarball}"
            echo "sha256=${tarball}.sha256"
          } >> "$GITHUB_OUTPUT"

      - name: Consume packed x86_64 archive
        env:
          TARBALL:  ${{ steps.pack.outputs.tarball }}
          SHASUM:   ${{ steps.pack.outputs.sha256 }}
          TAG:      ${{ needs.release.outputs.tag }}
        run: |
          set -euo pipefail
          test -f .github/engine-toolchain-image.txt
          test ! -L .github/engine-toolchain-image.txt
          test "$(wc -l < .github/engine-toolchain-image.txt)" -eq 1
          IFS= read -r ENGINE_TOOLCHAIN_IMAGE < .github/engine-toolchain-image.txt
          [[ "${ENGINE_TOOLCHAIN_IMAGE}" =~ ^us-central1-docker\.pkg\.dev/gen-lang-client-0864094636/engine-release-toolchains/engine-toolchain-bookworm@sha256:[0-9a-f]{64}$ ]]
          export ENGINE_TOOLCHAIN_IMAGE
          bash scripts/build_prebuilt_bookworm.sh \
            --consume "${GITHUB_WORKSPACE}" "${RUNNER_TEMP}" \
            "${TARBALL}" "${SHASUM}" "${TAG}"

      - name: Keep the verified tarball as a workflow artifact
        uses: actions/upload-artifact@ea165f8d65b6e75b540449e92b4886f43607fa02 # v4.6.2
        with:
          name: prebuilt-linux-x86_64
          path: |
            ${{ steps.pack.outputs.tarball }}
            ${{ steps.pack.outputs.sha256 }}
          if-no-files-found: error
          retention-days: 7
''',
    'prebuilt-arm': r'''    needs: release
    runs-on: ubuntu-22.04-arm
    permissions:
      contents: read
    outputs:
      tarball: ${{ steps.pack.outputs.tarball }}
      sha256: ${{ steps.pack.outputs.digest }}

    steps:
      - name: Checkout release commit
        uses: actions/checkout@11d5960a326750d5838078e36cf38b85af677262 # v4.4.0
        with:
          ref: ${{ inputs.dry_run && github.sha || needs.release.outputs.sha }}
          fetch-depth: 0   # the version helper still observes the git sha
          persist-credentials: false

      - name: Assert tag still names the emitted release commit
        if: ${{ !inputs.dry_run }}
        env:
          TAG: ${{ needs.release.outputs.tag }}
          SHA: ${{ needs.release.outputs.sha }}
        run: |
          set -euo pipefail
          if [[ ! "${SHA}" =~ ^[0-9a-f]{40}$ ]]; then
            echo "::error::invalid emitted release sha: ${SHA}" >&2
            exit 1
          fi
          test "$(git rev-parse "refs/tags/${TAG}^{commit}")" = "${SHA}"

      - name: Write the dry run's VERSION
        if: ${{ inputs.dry_run }}
        env:
          NEXT: ${{ needs.release.outputs.version }}
        run: printf '%s\n' "${NEXT}" > VERSION

      - name: Install Eigen3 (Linux)
        if: runner.os == 'Linux'
        run: |
          sudo apt-get update
          sudo apt-get install -y libeigen3-dev

      - name: Assert Eigen3 3.4.0 on ARM
        run: |
          set -euo pipefail
          macros=/usr/include/eigen3/Eigen/src/Core/util/Macros.h
          grep -Eq '^#define EIGEN_WORLD_VERSION[[:space:]]+3[[:space:]]*$' "${macros}"
          grep -Eq '^#define EIGEN_MAJOR_VERSION[[:space:]]+4[[:space:]]*$' "${macros}"
          grep -Eq '^#define EIGEN_MINOR_VERSION[[:space:]]+0[[:space:]]*$' "${macros}"

      - name: Configure
        env:
          TAG:         ${{ needs.release.outputs.tag }}
          TRIPLE:      linux-aarch64
        run: |
          set -euo pipefail
          stage="stage/pineforge-${TAG}-${TRIPLE}"
          echo "STAGE_DIR=${stage}" >> "$GITHUB_ENV"
          # FILE: the version identity is the VERSION file exactly, -rc.N
          # included, however the checkout's tags describe it; a dry run's
          # VERSION has no tag at all.
          cmake -B build \
            -DCMAKE_BUILD_TYPE=Release \
            -DEigen3_DIR:PATH=/usr/share/eigen3/cmake \
            -DFETCHCONTENT_FULLY_DISCONNECTED=ON \
            -DPINEFORGE_BUILD_TESTS=OFF \
            -DPINEFORGE_BUILD_TUTORIAL=OFF \
            -DPINEFORGE_VERSION_SOURCE=FILE \
            -DCMAKE_INSTALL_PREFIX="${PWD}/${stage}"
          grep -Fx 'Eigen3_DIR:PATH=/usr/share/eigen3/cmake' build/CMakeCache.txt

      - name: Build
        run: cmake --build build -j 4

      - name: Install to staging
        run: cmake --install build

      - name: Verify the staged version
        env:
          NEXT: ${{ needs.release.outputs.version }}
        run: |
          python3 scripts/release_version.py check-install \
            --prefix "${STAGE_DIR}" --expect "${NEXT}"

      - name: Fetch the v1.10.0 baseline archive for the glibc comparison
        env:
          GH_TOKEN: ${{ secrets.GITHUB_TOKEN }}
          TRIPLE: linux-aarch64
        run: |
          set -euo pipefail
          case "${TRIPLE}" in
            linux-x86_64) digest=cb412fbae9e8ba515de41dc31026c77d6c5e309693247bee26bb93c67d3c3543 ;;
            linux-aarch64) digest=982b16da2d5f5ee7c274615895484fce36bd740052a14d59b66576dca496d7bb ;;
            *) echo "::error::no v1.10.0 baseline archive for ${TRIPLE}" >&2; exit 1 ;;
          esac
          archive="pineforge-v1.10.0-${TRIPLE}.tar.gz"
          root="${RUNNER_TEMP}/glibc-baseline-${TRIPLE}"
          mkdir "${root}" "${root}/download" "${root}/tree"
          gh release download v1.10.0 --repo "${GITHUB_REPOSITORY}" \
            --pattern "${archive}" --dir "${root}/download"
          echo "${digest}  ${root}/download/${archive}" | sha256sum -c -
          tar -xzf "${root}/download/${archive}" -C "${root}/tree" \
            --no-same-owner --no-same-permissions
          echo "BASELINE_DIR=${root}/tree" >> "${GITHUB_ENV}"

      - name: Check every staged library's glibc floor
        env:
          TRIPLE: linux-aarch64
        run: |
          set -euo pipefail
          log="${RUNNER_TEMP}/prebuilt-glibc-${TRIPLE}"
          mkdir -p "${log}"
          if python3 scripts/check_prebuilt_glibc.py "${STAGE_DIR}" --baseline-root "${BASELINE_DIR}" > "${log}/stdout.jsonl" 2> "${log}/stderr.txt"; then
            checker_rc=0
          else checker_rc=$?; fi
          printf '%s\n' "${checker_rc}" > "${log}/exitcode.txt"
          cat "${log}/stdout.jsonl"
          cat "${log}/stderr.txt" >&2
          exit "${checker_rc}"

      - name: Bundle docs into tarball root
        run: |
          set -euo pipefail
          cp LICENSE NOTICE VERSION "${STAGE_DIR}/"

      - name: Pack tarball + sha256
        id: pack
        env:
          TAG:    ${{ needs.release.outputs.tag }}
          TRIPLE: linux-aarch64
        run: |
          set -euo pipefail
          base="pineforge-${TAG}-${TRIPLE}"
          tarball="${base}.tar.gz"
          tar -czf "${tarball}" -C "$(dirname "${STAGE_DIR}")" "${base}"
          sha256sum "${tarball}" > "${tarball}.sha256"
          digest=$(sha256sum "${tarball}")
          digest=${digest%% *}
          [[ "${digest}" =~ ^[0-9a-f]{64}$ ]]
          {
            echo "digest=${digest}"
            echo "tarball=${tarball}"
            echo "sha256=${tarball}.sha256"
          } >> "$GITHUB_OUTPUT"

      - name: Keep the verified tarball as a workflow artifact
        uses: actions/upload-artifact@ea165f8d65b6e75b540449e92b4886f43607fa02 # v4.6.2
        with:
          name: prebuilt-linux-aarch64
          path: |
            ${{ steps.pack.outputs.tarball }}
            ${{ steps.pack.outputs.sha256 }}
          if-no-files-found: error
          retention-days: 7
''',
    'upload': r'''    needs: [release, prebuilt-x86, prebuilt-arm]
    runs-on: ubuntu-24.04
    permissions:
      contents: write
    steps:
      - name: Download x86_64 tarball
        uses: actions/download-artifact@d3f86a106a0bac45b974a628896c90dbdf5c8093 # v4.3.0
        with:
          name: prebuilt-linux-x86_64
          path: artifacts/x86

      - name: Download ARM tarball
        uses: actions/download-artifact@d3f86a106a0bac45b974a628896c90dbdf5c8093 # v4.3.0
        with:
          name: prebuilt-linux-aarch64
          path: artifacts/arm

      - name: Verify both tarballs against build outputs
        env:
          TAG: ${{ needs.release.outputs.tag }}
          X86_TARBALL: ${{ needs.prebuilt-x86.outputs.tarball }}
          X86_SHA256: ${{ needs.prebuilt-x86.outputs.sha256 }}
          ARM_TARBALL: ${{ needs.prebuilt-arm.outputs.tarball }}
          ARM_SHA256: ${{ needs.prebuilt-arm.outputs.sha256 }}
        run: |
          set -euo pipefail
          [[ "${TAG}" =~ ^v[0-9]+\.[0-9]+\.[0-9]+(-rc\.[1-9][0-9]*)?$ ]]
          [[ "${X86_TARBALL}" == "pineforge-${TAG}-linux-x86_64.tar.gz" ]]
          [[ "${ARM_TARBALL}" == "pineforge-${TAG}-linux-aarch64.tar.gz" ]]
          [[ "${X86_SHA256}" =~ ^[0-9a-f]{64}$ && "${ARM_SHA256}" =~ ^[0-9a-f]{64}$ ]]
          test -f "artifacts/x86/${X86_TARBALL}"
          test ! -L "artifacts/x86/${X86_TARBALL}"
          test -f "artifacts/arm/${ARM_TARBALL}"
          test ! -L "artifacts/arm/${ARM_TARBALL}"
          printf '%s  %s\n' "${X86_SHA256}" "artifacts/x86/${X86_TARBALL}" \
            "${ARM_SHA256}" "artifacts/arm/${ARM_TARBALL}" | sha256sum --check --strict -
          # Recreate sidecars from the independently verified build outputs.
          printf '%s  %s\n' "${X86_SHA256}" "${X86_TARBALL}" > "artifacts/x86/${X86_TARBALL}.sha256"
          printf '%s  %s\n' "${ARM_SHA256}" "${ARM_TARBALL}" > "artifacts/arm/${ARM_TARBALL}.sha256"

      - name: Upload to release
        if: ${{ !inputs.dry_run }}
        env:
          GH_TOKEN: ${{ secrets.GITHUB_TOKEN }}
          GH_REPO: ${{ github.repository }}
          TAG: ${{ needs.release.outputs.tag }}
          X86_TARBALL: ${{ needs.prebuilt-x86.outputs.tarball }}
          ARM_TARBALL: ${{ needs.prebuilt-arm.outputs.tarball }}
        run: |
          set -euo pipefail
          gh release upload "${TAG}" \
            "artifacts/x86/${X86_TARBALL}" "artifacts/x86/${X86_TARBALL}.sha256" \
            "artifacts/arm/${ARM_TARBALL}" "artifacts/arm/${ARM_TARBALL}.sha256" --clobber
''',
}

PREBUILT_HOSTED_DIAGNOSTIC = r'''name: Prebuilt hosted diagnostic

on:
  pull_request:
    branches: [main]
    paths:
      - '.github/workflows/release.yml'
      - '.github/workflows/prebuilt-hosted-diagnostic.yml'
      - '.github/engine-toolchain-image.txt'
      - 'scripts/build_prebuilt_bookworm.sh'

permissions:
  contents: read

jobs:
  observe:
    if: ${{ github.event_name == 'pull_request' && github.event.pull_request.head.repo.full_name == github.repository && github.event.pull_request.head.repo.fork == false }}
    runs-on: ubuntu-24.04
    permissions:
      contents: read
    steps:
      - name: Checkout the exact same-repository PR head
        uses: actions/checkout@11d5960a326750d5838078e36cf38b85af677262 # v4.4.0
        with:
          repository: ${{ github.repository }}
          ref: ${{ github.event.pull_request.head.sha }}
          persist-credentials: false

      - name: Record host identity and Docker observations
        run: |
          set -euo pipefail
          id
          docker version --format '{{.Client.Version}} {{.Server.Version}}'
          docker info --format '{{.Driver}}'
'''

def release_option_c_workflow_findings(workflow: str) -> list[str]:
    """Compatibility entry point for the canonical strict split validator."""
    return _release_split_workflow_findings(workflow)


def prebuilt_hosted_diagnostic_findings(workflow: str) -> list[str]:
    if (_code(workflow) != _code(PREBUILT_HOSTED_DIAGNOSTIC)
            or [step.rstrip('\n') for step in _steps(_jobs(workflow).get('observe', ''))]
            != [step.rstrip('\n') for step in _steps(
                _jobs(PREBUILT_HOSTED_DIAGNOSTIC)['observe'])]):
        return ['prebuilt-hosted-diagnostic.yml must keep its read-only same-repository '
                'exact-head checkout and unauthenticated host observations']
    return []


# Git blob identity of the transport, including build and archive-consumer launch.
# A changed helper requires reviewing its source and controls before repinning.
# This is a source contract, never an engine/build/glibc verdict.
# expectation corrected: daaf2fe0541b5d0f8aab0746b35dcf069862afa3 -> f02008afa4d3503e3b71531b26853f7e712c9ffe, because hosted transport records real Docker versions and host UID/GID under /home/runner/work.
# Host UID 1001 and the container's 1001:123 identity remain required.
# expectation corrected: f02008afa4d3503e3b71531b26853f7e712c9ffe -> dc2f8a2768eed52109d49d1d1098f22201710477, because Docker's image Id is pinned to the recorded config digest, separately from the unchanged registry manifest digest.
# expectation corrected: dc2f8a2768eed52109d49d1d1098f22201710477 -> a7ecf38c891bc81424a89d8b97e35880cea9bd15, because the configure passes -DEigen3_DIR:PATH= so the cache line it checks is written with its type; the rest of the helper is unchanged.
# expectation corrected: a7ecf38c891bc81424a89d8b97e35880cea9bd15 -> 8e411a2e2cc459bcc2b2631a3b9305318627096a, because the helper can compile the libraries from counts and then packs them only if every C++ test passes with them; without its new last argument it runs the same commands as before.
# expectation corrected: 8e411a2e2cc459bcc2b2631a3b9305318627096a -> ec2086f6aeb42c3c5f1b1c1ab81ef62b47185f90, because with true the helper no longer runs the C++ tests, which take hours on the release's machine; with its further word, tested, it runs the same commands as with true before.
# expectation corrected: ec2086f6aeb42c3c5f1b1c1ab81ef62b47185f90 -> a5e3daed82d0df5bbf7e578b830a13196a9a2e18, because an installed release has one library more, libpineforge_compile_heap.so, and the helper asks for it beside the other three; the rest of the helper is unchanged.
RELEASE_BOOKWORM_HELPER_BLOB = 'a5e3daed82d0df5bbf7e578b830a13196a9a2e18'
# The helper delegates the shipped-archive execution to this exact consumer.
# This is a source contract, never a native-runtime verdict.
RELEASE_BOOKWORM_CONSUMER_BLOB = 'd066968913c0d4ff7358e6fd4dde2a794e1be600'


def release_prebuilt_image_findings(source: str) -> list[str]:
    """Bind the tracked one-line image input to the approved immutable source."""
    # expectation corrected: gke-runner-images -> engine-release-toolchains,
    # because the approved origin is now the self-managed release registry.
    # Compare the full literal, including the unchanged manifest and final LF.
    if source != ('us-central1-docker.pkg.dev/gen-lang-client-0864094636/'
                  'engine-release-toolchains/engine-toolchain-bookworm@sha256:'
                  '72fb3f2a4d3409e6050b17530585992784a21a4955b368cb8f8b392981abc780\n'):
        return ['release prebuilt toolchain pin must contain exactly the approved private '
                'Bookworm repository@sha256 line']
    return []


def release_prebuilt_helper_findings(source: str) -> list[str]:
    payload = source.encode('utf-8')
    actual = hashlib.sha1(b'blob ' + str(len(payload)).encode('ascii') + b'\0' + payload).hexdigest()
    if actual != RELEASE_BOOKWORM_HELPER_BLOB:
        return ['release prebuilt Bookworm helper differs from the reviewed immutable-image, '
                'bounded-mount, inside-build and no-fallback source contract']
    return []


def release_prebuilt_consumer_findings(source: str) -> list[str]:
    payload = source.encode('utf-8')
    actual = hashlib.sha1(b'blob ' + str(len(payload)).encode('ascii') + b'\0' + payload).hexdigest()
    if actual != RELEASE_BOOKWORM_CONSUMER_BLOB:
        return ['release prebuilt archive consumer differs from the reviewed full-library '
                'native consumer source contract']
    return []


# Split release publication keeps the existing main-tree writer and hub
# dispatch bodies. These are step contracts, not a fixture hash or execution.
RELEASE_SPLIT_DISPATCH = '''on:
  workflow_dispatch:
    inputs:
      bump:
        description: 'Version bump'
        required: true
        type: choice
        default: patch
        options:
          - patch
          - minor
          - major
      override:
        description: 'Exact version, X.Y.Z or X.Y.Z-rc.N (for example 1.0.0-rc.1); wins over bump'
        required: false
        type: string
        default: ''
      dry_run:
        description: 'Rehearse: build and verify the tarballs; commit, tag, release, upload and dispatch nothing'
        required: false
        type: boolean
        default: false
'''

# The box for x86_64 libraries that are compiled from counts. A workflow has all of it or
# nothing: the input, and in the build step its variable and the script's last argument.
RELEASE_COUNTED_INPUT = '''      counted:
        description: 'Compile the x86_64 libraries from counts of a training run'
        required: false
        type: boolean
        default: false
'''
RELEASE_COUNTED_STEP = {
    '          DRY_RUN: ${{ inputs.dry_run }}\n':
        '          DRY_RUN: ${{ inputs.dry_run }}\n          COUNTED: ${{ inputs.counted }}\n',
    ' "${TAG}" "${DRY_RUN}"\n': ' "${TAG}" "${DRY_RUN}" "${COUNTED}"\n',
}


def _release_has_counted(body: str) -> bool:
    """One part of the box in the x86 job asks for all the others."""
    return 'COUNTED' in body


def _release_with_counted(steps: str) -> str:
    for before, after in RELEASE_COUNTED_STEP.items():
        steps = steps.replace(before, after, 1)
    return steps


# Each optional set adds one rehearsal input: a dry run whose build of it fails.
RELEASE_SPLIT_EXTRA_INPUTS = {
    'mac': '''      mac_build_fails:
        description: 'With dry_run: make the Mac build fail, to see the release go on without its file'
        required: false
        type: boolean
        default: false
''',
    'live': '''      live_build_fails:
        description: 'With dry_run: make the build of the live programs fail, to see the release go on without them'
        required: false
        type: boolean
        default: false
''',
}


def _release_split_dispatch(jobs: dict[str, str]) -> str:
    counted = RELEASE_COUNTED_INPUT if _release_has_counted(jobs.get('prebuilt-x86', '')) else ''
    return RELEASE_SPLIT_DISPATCH + counted + ''.join(
        RELEASE_SPLIT_EXTRA_INPUTS[name] for name in _release_extra_sets(jobs))


RELEASE_SPLIT_MAC_BUILD_STEPS = r'''      - name: Refuse the Mac build in a rehearsal that asks for it
        if: ${{ inputs.dry_run && inputs.mac_build_fails }}
        run: |
          echo "::error::this rehearsal asked for a failing Mac build"
          exit 1

      - name: Build, pack and check the Mac archive
        id: pack
        env:
          TAG: ${{ needs.release.outputs.tag }}
          NEXT: ${{ needs.release.outputs.version }}
        run: bash scripts/build_prebuilt_macos.sh "${TAG}" "${NEXT}" .
'''

RELEASE_SPLIT_MAC_UPLOAD_STEPS = r'''      - name: Download the Mac tarball
        if: ${{ needs.prebuilt-macos.result == 'success' }}
        uses: actions/download-artifact@d3f86a106a0bac45b974a628896c90dbdf5c8093 # v4.3.0
        with:
          name: prebuilt-macos-arm64
          path: artifacts/macos

      - name: Verify the Mac tarball against the build output
        if: ${{ needs.prebuilt-macos.result == 'success' }}
        env:
          TAG: ${{ needs.release.outputs.tag }}
          MAC_TARBALL: ${{ needs.prebuilt-macos.outputs.tarball }}
          MAC_SHA256: ${{ needs.prebuilt-macos.outputs.sha256 }}
        run: |
          set -euo pipefail
          [[ "${TAG}" =~ ^v[0-9]+\.[0-9]+\.[0-9]+(-rc\.[1-9][0-9]*)?$ ]]
          [[ "${MAC_TARBALL}" == "pineforge-${TAG}-macos-arm64.tar.gz" ]]
          [[ "${MAC_SHA256}" =~ ^[0-9a-f]{64}$ ]]
          test -f "artifacts/macos/${MAC_TARBALL}"
          test ! -L "artifacts/macos/${MAC_TARBALL}"
          printf '%s  %s\n' "${MAC_SHA256}" "artifacts/macos/${MAC_TARBALL}" | sha256sum --check --strict -
          # Recreate the sidecar from the independently verified build output.
          printf '%s  %s\n' "${MAC_SHA256}" "${MAC_TARBALL}" > "artifacts/macos/${MAC_TARBALL}.sha256"

      - name: Add the Mac file to the release
        if: ${{ needs.prebuilt-macos.result == 'success' && !inputs.dry_run }}
        env:
          GH_TOKEN: ${{ secrets.GITHUB_TOKEN }}
          GH_REPO: ${{ github.repository }}
          TAG: ${{ needs.release.outputs.tag }}
          MAC_TARBALL: ${{ needs.prebuilt-macos.outputs.tarball }}
        run: |
          set -euo pipefail
          gh release upload "${TAG}" \
            "artifacts/macos/${MAC_TARBALL}" "artifacts/macos/${MAC_TARBALL}.sha256" --clobber
          # A run of this job that failed before may have said there was no file.
          line="This release has no file for Macs; its build failed."
          gh release view "${TAG}" --json body --jq .body | tr -d '\r' > notes.md
          if grep -Fxq "${line}" notes.md; then
            grep -Fxv "${line}" notes.md > notes.new || true
            gh release edit "${TAG}" --notes-file notes.new
          fi

      - name: Say that this release has no file for Macs
        if: ${{ needs.prebuilt-macos.result != 'success' }}
        env:
          GH_TOKEN: ${{ secrets.GITHUB_TOKEN }}
          GH_REPO: ${{ github.repository }}
          TAG: ${{ needs.release.outputs.tag }}
          DRY_RUN: ${{ inputs.dry_run }}
        run: |
          set -euo pipefail
          line="This release has no file for Macs; its build failed."
          echo "${line}" >> "${GITHUB_STEP_SUMMARY}"
          if [[ "${DRY_RUN}" == "true" ]]; then exit 0; fi
          gh release view "${TAG}" --json body --jq .body > notes.md
          grep -Fxq "${line}" notes.md && exit 0
          printf '\n%s\n' "${line}" >> notes.md
          gh release edit "${TAG}" --notes-file notes.md
'''

RELEASE_SPLIT_LIVE_BUILD_STEPS = r'''      - name: Refuse the live build in a rehearsal that asks for it
        if: ${{ inputs.dry_run && inputs.live_build_fails }}
        run: |
          echo "::error::this rehearsal asked for a failing build of the live programs"
          exit 1

      - name: Read which commit of the feed this release takes
        id: feed
        run: |
          set -euo pipefail
          test "$(wc -l < .github/live-feed-commit.txt)" -eq 1
          commit="$(cat .github/live-feed-commit.txt)"
          [[ "${commit}" =~ ^[0-9a-f]{40}$ ]]
          echo "commit=${commit}" >> "${GITHUB_OUTPUT}"

      - name: Checkout the feed at that commit
        uses: actions/checkout@11d5960a326750d5838078e36cf38b85af677262 # v4.4.0
        with:
          repository: pineforge-4pass/pineforge-data
          ref: ${{ steps.feed.outputs.commit }}
          path: pineforge-data
          persist-credentials: false

      - name: Install the libraries that go into the programs
        run: |
          sudo apt-get update
          sudo apt-get install -y ninja-build libeigen3-dev libsqlite3-dev libssl-dev zlib1g-dev

      - name: Build the pinned libcurl
        id: curl
        uses: ./.github/actions/setup-live-curl

      - name: Build, pack and try the live programs
        id: pack
        env:
          TAG: ${{ needs.release.outputs.tag }}
          NEXT: ${{ needs.release.outputs.version }}
          FEED_COMMIT: ${{ steps.feed.outputs.commit }}
          CURL_DIR: ${{ steps.curl.outputs.curl-dir }}
        run: |
          set -euo pipefail
          test "$(git -C pineforge-data rev-parse HEAD)" = "${FEED_COMMIT}"
          bash scripts/build_prebuilt_live.sh "${TAG}" "${NEXT}" @PLATFORM@ pineforge-data "${CURL_DIR}"
'''

RELEASE_SPLIT_LIVE_UPLOAD_STEPS = r'''      - name: Download the live programs for x86_64
        if: ${{ needs.prebuilt-live-x86.result == 'success' }}
        uses: actions/download-artifact@d3f86a106a0bac45b974a628896c90dbdf5c8093 # v4.3.0
        with:
          name: prebuilt-live-linux-x86_64
          path: artifacts/live

      - name: Download the live programs for arm64
        if: ${{ needs.prebuilt-live-arm.result == 'success' }}
        uses: actions/download-artifact@d3f86a106a0bac45b974a628896c90dbdf5c8093 # v4.3.0
        with:
          name: prebuilt-live-linux-aarch64
          path: artifacts/live

      - name: Verify the live programs against the build outputs
        env:
          TAG: ${{ needs.release.outputs.tag }}
          X86_RESULT: ${{ needs.prebuilt-live-x86.result }}
          X86_SHA256: ${{ needs.prebuilt-live-x86.outputs.sha256 }}
          ARM_RESULT: ${{ needs.prebuilt-live-arm.result }}
          ARM_SHA256: ${{ needs.prebuilt-live-arm.outputs.sha256 }}
        run: |
          set -euo pipefail
          [[ "${TAG}" =~ ^v[0-9]+\.[0-9]+\.[0-9]+(-rc\.[1-9][0-9]*)?$ ]]
          verify() {  # <platform> <result of its build> <sha256 from its build>
            if [[ "$2" != success ]]; then return 0; fi
            local tarball="pineforge-live-${TAG}-$1.tar.gz"
            [[ "$3" =~ ^[0-9a-f]{64}$ ]]
            test -f "artifacts/live/${tarball}"
            test ! -L "artifacts/live/${tarball}"
            printf '%s  %s\n' "$3" "artifacts/live/${tarball}" | sha256sum --check --strict -
            # Recreate the sidecar from the independently verified build output.
            printf '%s  %s\n' "$3" "${tarball}" > "artifacts/live/${tarball}.sha256"
          }
          verify linux-x86_64 "${X86_RESULT}" "${X86_SHA256}"
          verify linux-aarch64 "${ARM_RESULT}" "${ARM_SHA256}"

      - name: Add the live programs to the release
        if: ${{ !inputs.dry_run && (needs.prebuilt-live-x86.result == 'success' || needs.prebuilt-live-arm.result == 'success') }}
        env:
          GH_TOKEN: ${{ secrets.GITHUB_TOKEN }}
          GH_REPO: ${{ github.repository }}
          TAG: ${{ needs.release.outputs.tag }}
        run: |
          set -euo pipefail
          # Only checked archives and their sums lie in this folder.
          gh release upload "${TAG}" artifacts/live/pineforge-live-* --clobber

      - name: Say which live programs this release does not have
        env:
          GH_TOKEN: ${{ secrets.GITHUB_TOKEN }}
          GH_REPO: ${{ github.repository }}
          TAG: ${{ needs.release.outputs.tag }}
          DRY_RUN: ${{ inputs.dry_run }}
          X86_RESULT: ${{ needs.prebuilt-live-x86.result }}
          ARM_RESULT: ${{ needs.prebuilt-live-arm.result }}
        run: |
          set -euo pipefail
          : > notes.md
          if [[ "${DRY_RUN}" != "true" ]]; then
            gh release view "${TAG}" --json body --jq .body | tr -d '\r' > notes.md
          fi
          cp notes.md before.md
          # A line stands in the notes only while its build has failed: a later run of
          # this job that has the file takes the line out again.
          note() {  # <result of the build> <line>
            if [[ "$1" != success ]]; then
              echo "$2" >> "${GITHUB_STEP_SUMMARY}"
              if ! grep -Fxq "$2" notes.md; then printf '\n%s\n' "$2" >> notes.md; fi
            elif grep -Fxq "$2" notes.md; then
              grep -Fxv "$2" notes.md > notes.new || true
              mv notes.new notes.md
            fi
          }
          note "${X86_RESULT}" "This release has no ready live programs for Linux on x86_64; their build failed."
          note "${ARM_RESULT}" "This release has no ready live programs for Linux on arm64; their build failed."
          if [[ "${DRY_RUN}" != "true" ]] && ! cmp -s before.md notes.md; then
            gh release edit "${TAG}" --notes-file notes.md
          fi
'''

RELEASE_SPLIT_RELEASE_STEPS = r'''      - name: Mint org App token
        id: app
        uses: actions/create-github-app-token@d72941d797fd3113feb6b93fd0dec494b13a2547 # v1.12.0
        with:
          app-id: ${{ secrets.PINEFORGE_APP_ID }}
          private-key: ${{ secrets.PINEFORGE_APP_PRIVATE_KEY }}
          owner: ${{ github.repository_owner }}
          repositories: pineforge-engine

      - name: Checkout (full history)
        uses: actions/checkout@11d5960a326750d5838078e36cf38b85af677262 # v4.4.0
        with:
          fetch-depth: 0
          # App token bypasses the org ruleset (PR-required) for the bump push.
          token: ${{ steps.app.outputs.token }}

      - name: Configure git identity
        run: |
          git config user.name  "github-actions[bot]"
          git config user.email "41898282+github-actions[bot]@users.noreply.github.com"

      # Phase 1 also accepts an App-pushed two-file bump on a gated PR merge.
      # No matching post-merge push run yet: refuse; retry after it exists.
      # The gate requires one active main pull_request ruleset whose own
      # bypass_actors is exactly Integration 4105147 with bypass_mode always.
      # Other rulesets' bypass lists do not supply or invalidate that barrier.
      # The gate needs bypass_actors visible on every branch ruleset in the inventory.
      # If the release App token cannot see them, the bump is refused.
      # release-ruleset-probe.yml reports whether it can. contents: write scopes GITHUB_TOKEN.
      - name: Refuse unless pineforge/verify and pineforge/parity are green
        id: gate
        env:
          GH_TOKEN: ${{ steps.app.outputs.token }}
          GITHUB_REPOSITORY: ${{ github.repository }}
          GITHUB_SHA: ${{ github.sha }}
          GITHUB_REF: ${{ github.ref }}
        run: |
          python3 scripts/ci_release_gate.py gate \
            --repo "${GITHUB_REPOSITORY}" --sha "${GITHUB_SHA}" --ref "${GITHUB_REF}"

      # current / next / tag / prerelease / previous (the release-notes base),
      # validated; see scripts/release_version.py.
      - name: Compute next version
        id: bump
        env:
          BUMP:     ${{ inputs.bump }}
          OVERRIDE: ${{ inputs.override }}
        run: |
          set -euo pipefail
          git tag --list 'v*' > "${RUNNER_TEMP}/tags.txt"
          python3 scripts/release_version.py next \
            --bump "${BUMP}" --override "${OVERRIDE}" \
            --tags-file "${RUNNER_TEMP}/tags.txt" \
            --github-output "${GITHUB_OUTPUT}"

      - name: Refuse if tag already exists
        env:
          TAG: ${{ steps.bump.outputs.tag }}
        run: |
          if git rev-parse -q --verify "refs/tags/${TAG}" >/dev/null; then
            echo "tag ${TAG} already exists -- pick a different bump" >&2
            exit 1
          fi

      # The run-failure catalog's assets, before anything is committed. PREV
      # is where the release notes start (scripts/release_version.py's
      # previous: the previous final release for a final one); BASE, the
      # newest release tag HEAD reaches, is where the checked-in diff starts
      # (its --check). When BASE is PREV, run_failure_codes_diff-<tag>.json is
      # the checked-in diff stamped. When BASE is a release candidate after
      # PREV -- a final release that follows its candidates -- it is a fresh
      # diff from the catalog PREV published, so the stable channel sees every
      # code the candidates added, and the checked-in diff stamped is the chain
      # step, run_failure_codes_diff-<tag>-from-<BASE>.json, which keeps the
      # chain through every release, candidates included, unbroken. --stamp
      # refuses any other BASE (a PREV that HEAD does not reach), a catalog
      # changed after the checked-in diff was generated, a removed code, a
      # release that adds or changes codes but is no minor or major release,
      # and an added code whose `since` is not this release (a candidate's
      # X.Y.Z). --reset computes the diff main starts from after this release:
      # from this tag and this catalog, nothing added.
      - name: Stamp the run-failure catalog diff
        id: catalog
        env:
          NEXT: ${{ steps.bump.outputs.next }}
          TAG:  ${{ steps.bump.outputs.tag }}
          PREV: ${{ steps.bump.outputs.previous }}
        run: |
          set -euo pipefail
          base="$(git describe --tags --abbrev=0 --match 'v[0-9]*' HEAD)"
          assets="${RUNNER_TEMP}/run-failure-catalog"
          chain="run_failure_codes_diff-${TAG}-from-${base}.json"
          mkdir -p "${assets}"
          python3 scripts/gen_run_failure_catalog_diff.py --stamp \
            --to-version "${NEXT}" --previous-tag "${PREV}" \
            --output "${assets}/run_failure_codes_diff-${TAG}.json" \
            --chain-output "${assets}/${chain}"
          if [[ ! -f "${assets}/${chain}" ]]; then chain=""; fi
          cp docker/run_failure_codes.json "${assets}/run_failure_codes-${TAG}.json"
          python3 scripts/gen_run_failure_catalog_diff.py --reset --tag "${TAG}" \
            --output "${RUNNER_TEMP}/run_failure_codes_diff.reset.json"
          {
            echo "base=${base}"
            echo "assets=${assets}"
            echo "chain=${chain}"
            echo "reset=${RUNNER_TEMP}/run_failure_codes_diff.reset.json"
          } >> "${GITHUB_OUTPUT}"

      # The reset diff rides the VERSION bump's commit, and the guard main runs
      # from now on (--check: the diff starts at the newest tag HEAD reaches)
      # must pass on the tagged commit before anything is pushed. The commit
      # and the tag go up in one atomic push: both land or neither does, so
      # main never holds a diff reset to a tag the remote lacks. Keep these
      # exact two modified regular files: the release gate exempts no others.
      #
      # When a step fails after this push (gh release create, say), the tag
      # exists and re-running this run stops at "Compute next version" (tag
      # vX already exists); the tagged tree holds the reset diff, which stamps
      # nothing. Rebuild the
      # assets from git alone, byte for byte what the stamp step wrote, in any
      # checkout with the tags (PREV is the run's "Compute next version"
      # previous; the stamp step's log names the start of each diff it wrote):
      #   python3 scripts/gen_run_failure_catalog_diff.py --stamp --to-tag <tag> \
      #     --previous-tag <PREV> --output run_failure_codes_diff-<tag>.json
      #   git show <tag>:docker/run_failure_codes.json > run_failure_codes-<tag>.json
      # and, when the run wrote a chain step from <BASE>, the same --stamp
      # --to-tag with --previous-tag <BASE> --output
      # run_failure_codes_diff-<tag>-from-<BASE>.json. (Equivalently, check
      # out <tag>^, the dispatched commit, and run the stamp step's own
      # --stamp --to-version there.) Then create the release by hand with
      # those assets (gh release create <tag> --verify-tag), its notes as the
      # notes step writes them; the prebuilt and notify-hub jobs need it and
      # did not run.
      - name: Write bumped VERSION, commit, tag, push
        id: publish
        if: ${{ !inputs.dry_run }}
        env:
          NEXT:  ${{ steps.bump.outputs.next }}
          TAG:   ${{ steps.bump.outputs.tag }}
          RESET: ${{ steps.catalog.outputs.reset }}
        run: |
          set -euo pipefail
          printf '%s\n' "${NEXT}" > VERSION
          cp "${RESET}" docker/run_failure_codes_diff.json
          git add VERSION docker/run_failure_codes_diff.json
          git commit -m "chore(release): ${TAG}"
          git tag -a "${TAG}" -m "Release ${TAG}"
          python3 scripts/gen_run_failure_catalog_diff.py --check
          git push --atomic origin HEAD "${TAG}"
          echo "sha=$(git rev-parse HEAD)" >> "$GITHUB_OUTPUT"

      # The range starts at scripts/release_version.py's `previous`: the last
      # tag below this release in semver order (git's v:refname sort puts
      # X.Y.Z-rc.N above X.Y.Z), and the last final release for a final one.
      # A dry run has no tag yet and ends the range at the dispatched commit.
      - name: Generate release notes
        id: notes
        env:
          TAG:       ${{ steps.bump.outputs.tag }}
          PREV:      ${{ steps.bump.outputs.previous }}
          RANGE_END: ${{ inputs.dry_run && github.sha || steps.bump.outputs.tag }}
          BASE:      ${{ steps.catalog.outputs.base }}
          CHAIN:     ${{ steps.catalog.outputs.chain }}
        run: |
          set -euo pipefail
          {
            echo "## ${TAG}"
            echo
            if [[ -n "$PREV" ]]; then
              echo "### Changes since ${PREV}"
              echo
              git log --pretty=format:'- %s (%h)' "${PREV}..${RANGE_END}"
            else
              echo "### Initial release"
              echo
              git log --pretty=format:'- %s (%h)' "${RANGE_END}"
            fi
            echo
            echo
            echo "### Prebuilt libraries"
            echo
            echo "Linux amd64 and arm64 static-lib + headers tarballs are attached below (C ABI)."
            echo "For the full PineScript -> backtest image, use \`ghcr.io/pineforge-4pass/pineforge-release\`."
            echo
            echo "### Run-failure codes"
            echo
            echo "\`run_failure_codes-${TAG}.json\` is the run-failure code catalog this release publishes;"
            echo "\`run_failure_codes_diff-${TAG}.json\` lists its changes since ${PREV}."
            if [[ -n "${CHAIN}" ]]; then
              echo "\`${CHAIN}\` lists them since ${BASE}, the release candidate before this release:"
              echo "the step in the chain of diffs through every release, candidates included."
            fi
          } > RELEASE_NOTES.md
          echo "path=RELEASE_NOTES.md" >> "$GITHUB_OUTPUT"

      # A release candidate is a GitHub prerelease, which GitHub never marks
      # "Latest".
      - name: Create GitHub Release
        if: ${{ !inputs.dry_run }}
        env:
          GH_TOKEN:   ${{ secrets.GITHUB_TOKEN }}
          TAG:        ${{ steps.bump.outputs.tag }}
          NOTES:      ${{ steps.notes.outputs.path }}
          PRERELEASE: ${{ steps.bump.outputs.prerelease }}
          ASSETS:     ${{ steps.catalog.outputs.assets }}
        run: |
          set -euo pipefail
          prerelease=()
          if [[ "${PRERELEASE}" == "true" ]]; then prerelease=(--prerelease); fi
          # The catalog, its diff, and the chain step when there is one.
          gh release create "${TAG}" \
            --title "${TAG}" \
            --notes-file "${NOTES}" \
            --verify-tag \
            "${prerelease[@]}" \
            "${ASSETS}"/*.json

      - name: Dry run summary
        if: ${{ inputs.dry_run }}
        env:
          CURRENT:    ${{ steps.bump.outputs.current }}
          NEXT:       ${{ steps.bump.outputs.next }}
          TAG:        ${{ steps.bump.outputs.tag }}
          PRERELEASE: ${{ steps.bump.outputs.prerelease }}
          PREV:       ${{ steps.bump.outputs.previous }}
          NOTES:      ${{ steps.notes.outputs.path }}
          RUN_ID:     ${{ github.run_id }}
          BASE:       ${{ steps.catalog.outputs.base }}
          CHAIN:      ${{ steps.catalog.outputs.chain }}
        run: |
          set -euo pipefail
          {
            echo "## Dry run: ${CURRENT} -> ${NEXT}"
            echo
            echo "- would commit VERSION=${NEXT} and the run-failure catalog diff reset to ${TAG}, and push it with the tag ${TAG} in one atomic push"
            echo "- would create the GitHub release ${TAG} (prerelease: ${PRERELEASE}), notes since ${PREV:-the first commit}"
            echo "- would attach run_failure_codes-${TAG}.json and run_failure_codes_diff-${TAG}.json (stamped ${PREV} -> ${NEXT}; kept as a workflow artifact)"
            if [[ -n "${CHAIN}" ]]; then
              echo "- and the chain step ${CHAIN} (stamped ${BASE} -> ${NEXT}; kept too)"
            fi
            echo "- would dispatch engine-release to pineforge-release with client_payload {\"version\": \"${TAG}\", \"prerelease\": ${PRERELEASE}, \"run_id\": ${RUN_ID}}"
            echo
            cat "${NOTES}"
          } >> "${GITHUB_STEP_SUMMARY}"
          cat "${GITHUB_STEP_SUMMARY}"

      - name: Keep the dry run's run-failure catalog assets as a workflow artifact
        if: ${{ inputs.dry_run }}
        uses: actions/upload-artifact@ea165f8d65b6e75b540449e92b4886f43607fa02 # v4.6.2
        with:
          name: run-failure-catalog-${{ steps.bump.outputs.tag }}
          path: ${{ steps.catalog.outputs.assets }}
          retention-days: 7
'''
RELEASE_SPLIT_NOTIFY_STEPS = r'''      - name: Mint org App token (hub dispatch)
        id: app
        uses: actions/create-github-app-token@d72941d797fd3113feb6b93fd0dec494b13a2547 # v1.12.0
        with:
          app-id: ${{ secrets.PINEFORGE_APP_ID }}
          private-key: ${{ secrets.PINEFORGE_APP_PRIVATE_KEY }}
          owner: ${{ github.repository_owner }}
          repositories: pineforge-release

      # client_payload = {version: vX.Y.Z[-rc.N], prerelease: true|false,
      # run_id}. -F sends prerelease as a JSON boolean and run_id as a
      # number. The hub never publishes a prerelease to its stable or
      # `latest` channels and pairs the engine with codegen of the same
      # version.
      - name: Dispatch engine-release -> pineforge-release
        env:
          GH_TOKEN:   ${{ steps.app.outputs.token }}
          ENGINE_TAG: ${{ needs.release.outputs.tag }}
          PRERELEASE: ${{ needs.release.outputs.prerelease }}
          RUN_ID:     ${{ github.run_id }}
        run: |
          set -euo pipefail
          gh api repos/pineforge-4pass/pineforge-release/dispatches \
            -f event_type=engine-release \
            -F "client_payload[version]=${ENGINE_TAG}" \
            -F "client_payload[prerelease]=${PRERELEASE}" \
            -F "client_payload[run_id]=${RUN_ID}"
          echo "dispatched engine-release -> pineforge-release (${ENGINE_TAG}, prerelease=${PRERELEASE})"
'''


RELEASE_SPLIT_HEADERS = {
    'release': '''    permissions:
      contents: write
    runs-on: ubuntu-24.04
    environment: release
    outputs:
      tag:        ${{ steps.bump.outputs.tag }}
      sha:        ${{ steps.publish.outputs.sha }}
      version:    ${{ steps.bump.outputs.next }}
      prerelease: ${{ steps.bump.outputs.prerelease }}
''',
    'prebuilt-x86': '''    needs: release
    if: ${{ github.event_name == 'workflow_dispatch' && github.ref == 'refs/heads/main' && github.workflow_ref == format('pineforge-4pass/pineforge-engine/.github/workflows/release.yml@{0}', github.ref) }}
    runs-on: ubuntu-24.04
    permissions:
      contents: read
      id-token: write
    outputs:
      tarball: ${{ steps.pack.outputs.tarball }}
      sha256: ${{ steps.pack.outputs.digest }}
''',
    'prebuilt-arm': '''    needs: release
    runs-on: ubuntu-22.04-arm
    permissions:
      contents: read
    outputs:
      tarball: ${{ steps.pack.outputs.tarball }}
      sha256: ${{ steps.pack.outputs.digest }}
''',
    'upload': '''    needs: [release, prebuilt-x86, prebuilt-arm]
    runs-on: ubuntu-24.04
    permissions:
      contents: write
''',
    'notify-hub': '''    permissions:
      contents: read
    needs: [release, upload]
    if: ${{ !inputs.dry_run }}
    runs-on: ubuntu-24.04
    environment: release
''',
    'prebuilt-macos': '''    needs: release
    runs-on: macos-26
    permissions:
      contents: read
    outputs:
      tarball: ${{ steps.pack.outputs.tarball }}
      sha256: ${{ steps.pack.outputs.digest }}
''',
    'upload-macos': '''    needs: [release, prebuilt-macos]
    if: ${{ !cancelled() && needs.release.result == 'success' }}
    runs-on: ubuntu-24.04
    permissions:
      contents: write
''',
    'prebuilt-live-x86': '''    needs: release
    runs-on: ubuntu-22.04
    permissions:
      contents: read
    outputs:
      tarball: ${{ steps.pack.outputs.tarball }}
      sha256: ${{ steps.pack.outputs.digest }}
''',
    'prebuilt-live-arm': '''    needs: release
    runs-on: ubuntu-22.04-arm
    permissions:
      contents: read
    outputs:
      tarball: ${{ steps.pack.outputs.tarball }}
      sha256: ${{ steps.pack.outputs.digest }}
''',
    'upload-live': '''    needs: [release, prebuilt-live-x86, prebuilt-live-arm]
    if: ${{ !cancelled() && needs.release.result == 'success' }}
    runs-on: ubuntu-24.04
    permissions:
      contents: write
''',
}

RELEASE_SPLIT_CALLER_STEP = r'''      - name: Refuse an untrusted toolchain caller
        env:
          EVENT: ${{ github.event_name }}
          REF: ${{ github.ref }}
          WORKFLOW_REF: ${{ github.workflow_ref }}
        run: |
          set -euo pipefail
          [[ "${EVENT}" == workflow_dispatch ]]
          case "${REF}" in refs/heads/main) ;; *) exit 1 ;; esac
          [[ "${WORKFLOW_REF}" == "pineforge-4pass/pineforge-engine/.github/workflows/release.yml@${REF}" ]]
'''

RELEASE_SPLIT_IMAGE_READ = r'''          test -f .github/engine-toolchain-image.txt
          test ! -L .github/engine-toolchain-image.txt
          test "$(wc -l < .github/engine-toolchain-image.txt)" -eq 1
          IFS= read -r ENGINE_TOOLCHAIN_IMAGE < .github/engine-toolchain-image.txt
          [[ "${ENGINE_TOOLCHAIN_IMAGE}" =~ ^us-central1-docker\.pkg\.dev/gen-lang-client-0864094636/engine-release-toolchains/engine-toolchain-bookworm@sha256:[0-9a-f]{64}$ ]]
          export ENGINE_TOOLCHAIN_IMAGE
'''

RELEASE_SPLIT_TOOLCHAIN_STEPS = r'''      - name: Authenticate the dedicated toolchain reader
        id: toolchain-auth
        uses: google-github-actions/auth@7c6bc770dae815cd3e89ee6cdf493a5fab2cc093 # v3.0.0
        with:
          workload_identity_provider: projects/76767776102/locations/global/workloadIdentityPools/pineforge-github/providers/github-oidc
          service_account: engine-release-toolchainreader@gen-lang-client-0864094636.iam.gserviceaccount.com
          create_credentials_file: false
          export_environment_variables: false
          token_format: access_token

      - name: Log in to the private toolchain registry
        env:
          REGISTRY_ACCESS_TOKEN: ${{ steps.toolchain-auth.outputs.access_token }}
        run: |
          set -euo pipefail
          printf '%s' "${REGISTRY_ACCESS_TOKEN}" | docker login us-central1-docker.pkg.dev --username oauth2accesstoken --password-stdin

      - name: Pull the private pinned toolchain and record observations
        run: |
          set -euo pipefail
''' + RELEASE_SPLIT_IMAGE_READ + r'''          started=$(date +%s)
          if docker pull "${ENGINE_TOOLCHAIN_IMAGE}"; then pull_rc=0; else pull_rc=$?; fi
          printf 'pull_exit=%s\nelapsed_seconds=%s\n' "${pull_rc}" "$(( $(date +%s) - started ))"
          if [[ "${pull_rc}" != 0 ]]; then exit "${pull_rc}"; fi
          docker image inspect --format 'size_bytes={{.Size}}' "${ENGINE_TOOLCHAIN_IMAGE}"

      - name: Build x86_64 in pinned Bookworm
        env:
          SOURCE_SHA: ${{ inputs.dry_run && github.sha || needs.release.outputs.sha }}
          NEXT: ${{ needs.release.outputs.version }}
          TAG: ${{ needs.release.outputs.tag }}
          DRY_RUN: ${{ inputs.dry_run }}
        run: |
          set -euo pipefail
''' + RELEASE_SPLIT_IMAGE_READ + r'''          bash scripts/build_prebuilt_bookworm.sh \
            "${GITHUB_WORKSPACE}" "${RUNNER_TEMP}" "${SOURCE_SHA}" "${NEXT}" "${TAG}" "${DRY_RUN}"
'''

RELEASE_SPLIT_PACK_STEP = r'''      - name: Pack tarball + sha256
        id: pack
        env:
          TAG:    ${{ needs.release.outputs.tag }}
          TRIPLE: @TRIPLE@
        run: |
          set -euo pipefail
          base="pineforge-${TAG}-${TRIPLE}"
          tarball="${base}.tar.gz"
          tar -czf "${tarball}" -C "$(dirname "${STAGE_DIR}")" "${base}"
          sha256sum "${tarball}" > "${tarball}.sha256"
          digest=$(sha256sum "${tarball}")
          digest=${digest%% *}
          [[ "${digest}" =~ ^[0-9a-f]{64}$ ]]
          {
            echo "digest=${digest}"
            echo "tarball=${tarball}"
            echo "sha256=${tarball}.sha256"
          } >> "$GITHUB_OUTPUT"
'''
RELEASE_SPLIT_RETAIN_STEP = '''      - name: Keep the verified tarball as a workflow artifact
        uses: actions/upload-artifact@ea165f8d65b6e75b540449e92b4886f43607fa02 # v4.6.2
        with:
          name: prebuilt-@TRIPLE@
          path: |
            ${{ steps.pack.outputs.tarball }}
            ${{ steps.pack.outputs.sha256 }}
          if-no-files-found: error
          retention-days: 7
'''
RELEASE_SPLIT_UPLOAD_STEPS = r'''      - name: Download x86_64 tarball
        uses: actions/download-artifact@d3f86a106a0bac45b974a628896c90dbdf5c8093 # v4.3.0
        with:
          name: prebuilt-linux-x86_64
          path: artifacts/x86

      - name: Download ARM tarball
        uses: actions/download-artifact@d3f86a106a0bac45b974a628896c90dbdf5c8093 # v4.3.0
        with:
          name: prebuilt-linux-aarch64
          path: artifacts/arm

      - name: Verify both tarballs against build outputs
        env:
          TAG: ${{ needs.release.outputs.tag }}
          X86_TARBALL: ${{ needs.prebuilt-x86.outputs.tarball }}
          X86_SHA256: ${{ needs.prebuilt-x86.outputs.sha256 }}
          ARM_TARBALL: ${{ needs.prebuilt-arm.outputs.tarball }}
          ARM_SHA256: ${{ needs.prebuilt-arm.outputs.sha256 }}
        run: |
          set -euo pipefail
          [[ "${TAG}" =~ ^v[0-9]+\.[0-9]+\.[0-9]+(-rc\.[1-9][0-9]*)?$ ]]
          [[ "${X86_TARBALL}" == "pineforge-${TAG}-linux-x86_64.tar.gz" ]]
          [[ "${ARM_TARBALL}" == "pineforge-${TAG}-linux-aarch64.tar.gz" ]]
          [[ "${X86_SHA256}" =~ ^[0-9a-f]{64}$ && "${ARM_SHA256}" =~ ^[0-9a-f]{64}$ ]]
          test -f "artifacts/x86/${X86_TARBALL}"
          test ! -L "artifacts/x86/${X86_TARBALL}"
          test -f "artifacts/arm/${ARM_TARBALL}"
          test ! -L "artifacts/arm/${ARM_TARBALL}"
          printf '%s  %s\n' "${X86_SHA256}" "artifacts/x86/${X86_TARBALL}" \
            "${ARM_SHA256}" "artifacts/arm/${ARM_TARBALL}" | sha256sum --check --strict -
          # Recreate sidecars from the independently verified build outputs.
          printf '%s  %s\n' "${X86_SHA256}" "${X86_TARBALL}" > "artifacts/x86/${X86_TARBALL}.sha256"
          printf '%s  %s\n' "${ARM_SHA256}" "${ARM_TARBALL}" > "artifacts/arm/${ARM_TARBALL}.sha256"

      - name: Upload to release
        if: ${{ !inputs.dry_run }}
        env:
          GH_TOKEN: ${{ secrets.GITHUB_TOKEN }}
          GH_REPO: ${{ github.repository }}
          TAG: ${{ needs.release.outputs.tag }}
          X86_TARBALL: ${{ needs.prebuilt-x86.outputs.tarball }}
          ARM_TARBALL: ${{ needs.prebuilt-arm.outputs.tarball }}
        run: |
          set -euo pipefail
          gh release upload "${TAG}" \
            "artifacts/x86/${X86_TARBALL}" "artifacts/x86/${X86_TARBALL}.sha256" \
            "artifacts/arm/${ARM_TARBALL}" "artifacts/arm/${ARM_TARBALL}.sha256" --clobber
'''


def _release_split_build_steps(triple: str, counted: bool = False) -> list[str]:
    """Reuse each applicable legacy guard, with literal per-job architecture."""
    common = {_step_values(step, 'name')[0]: step.rstrip('\n')
              for step in _steps(RELEASE_PREBUILT_STEPS)}

    def shared(name: str, *, unconditional: bool = False) -> str:
        step = common[name].replace('${{ matrix.triple }}', triple)
        if unconditional:
            step = re.sub(r"(?m)^        if: .*\n", '', step)
        return step

    steps = [shared(name) for name in (
        'Checkout release commit', 'Assert tag still names the emitted release commit',
        "Write the dry run's VERSION")]
    if triple == 'linux-x86_64':
        steps.insert(0, RELEASE_SPLIT_CALLER_STEP)
        toolchain = RELEASE_SPLIT_TOOLCHAIN_STEPS
        steps += _steps(_release_with_counted(toolchain) if counted else toolchain)
    else:
        steps.append(shared('Install Eigen3 (Linux)'))
        steps += [shared(name, unconditional=True) for name in (
            'Assert Eigen3 3.4.0 on ARM', 'Configure', 'Build', 'Install to staging')]
    steps += [shared(name) for name in (
        'Verify the staged version',
        'Fetch the v1.10.0 baseline archive for the glibc comparison',
        "Check every staged library's glibc floor", 'Bundle docs into tarball root')]
    steps.append(RELEASE_SPLIT_PACK_STEP.replace('@TRIPLE@', triple))
    if triple == 'linux-x86_64':
        consumer = shared('Consume packed x86_64 archive', unconditional=True)
        consumer = consumer.replace(
            '          ENGINE_TOOLCHAIN_IMAGE: ${{ vars.ENGINE_TOOLCHAIN_IMAGE }}\n', '')
        consumer = consumer.replace(
            '          bash scripts/build_prebuilt_bookworm.sh',
            RELEASE_SPLIT_IMAGE_READ + '          bash scripts/build_prebuilt_bookworm.sh')
        steps.append(consumer)
    steps.append(RELEASE_SPLIT_RETAIN_STEP.replace('@TRIPLE@', triple))
    return [step.rstrip('\n') for step in steps]


# The jobs that build a further file: their own steps, and what they keep it as.
RELEASE_SPLIT_EXTRA_BUILDS = {
    'prebuilt-macos': (RELEASE_SPLIT_MAC_BUILD_STEPS, 'macos-arm64'),
    'prebuilt-live-x86': (RELEASE_SPLIT_LIVE_BUILD_STEPS.replace('@PLATFORM@', 'linux-x86_64'),
                          'live-linux-x86_64'),
    'prebuilt-live-arm': (RELEASE_SPLIT_LIVE_BUILD_STEPS.replace('@PLATFORM@', 'linux-aarch64'),
                          'live-linux-aarch64'),
}


def _release_split_extra_build_steps(job: str) -> list[str]:
    """The ARM job's source steps, then the script that builds and checks the further file."""
    own, artifact = RELEASE_SPLIT_EXTRA_BUILDS[job]
    steps = _release_split_build_steps('linux-aarch64')[:3]  # checkout, tag, dry run VERSION
    steps += _steps(own)
    steps.append(RELEASE_SPLIT_RETAIN_STEP.replace('@TRIPLE@', artifact))
    return [step.rstrip('\n') for step in steps]


def _release_split_steps(job: str, counted: bool = False) -> list[str]:
    if job in ('prebuilt-x86', 'prebuilt-arm'):
        return _release_split_build_steps(
            'linux-x86_64' if job == 'prebuilt-x86' else 'linux-aarch64', counted)
    if job in RELEASE_SPLIT_EXTRA_BUILDS:
        return _release_split_extra_build_steps(job)
    template = {'release': RELEASE_SPLIT_RELEASE_STEPS,
                'upload': RELEASE_SPLIT_UPLOAD_STEPS,
                'upload-macos': RELEASE_SPLIT_MAC_UPLOAD_STEPS,
                'upload-live': RELEASE_SPLIT_LIVE_UPLOAD_STEPS,
                'notify-hub': RELEASE_SPLIT_NOTIFY_STEPS}[job]
    return [step.rstrip('\n') for step in _steps(template)]


EIGEN_DIR_UNTYPED = '-DEigen3_DIR=/usr/share/eigen3/cmake'
EIGEN_DIR_TYPED = '-DEigen3_DIR:PATH=/usr/share/eigen3/cmake'


def _release_split_job_findings(job: str, body: str) -> list[str]:
    findings = []
    metadata = []
    in_steps, step_mappings = False, 0
    for line in body.splitlines():
        if line.strip() and not line.lstrip().startswith('#') and _indent(line) <= 4:
            in_steps = line == '    steps:'
            if in_steps:
                step_mappings += 1
                continue
        if not in_steps:
            metadata.append(line)
    if step_mappings != 1 or _code('\n'.join(metadata)) != _code(RELEASE_SPLIT_HEADERS[job]):
        findings.append(f'release.yml {job} must retain its reviewed header, permissions, '
                        'dependencies and outputs')
    steps = _steps(body)
    reviewed = _release_split_steps(job, _release_has_counted(body))
    if [step.rstrip('\n') for step in steps] != reviewed:
        findings.append(f'release.yml {job} must retain exactly its reviewed ordered steps')
    for required_step in reviewed:
        name, = _step_values(required_step, 'name')
        actual = _step_named(steps, '      - name: ' + name)
        if actual.rstrip('\n') != required_step:
            findings.append(f'release.yml {job} must retain step {name} '
                            'with its reviewed command and context')
            if name == "Check every staged library's glibc floor":
                findings.append(f'release.yml {job} must retain the raw single-line all-library '
                                'glibc checker invocation and its run context')
    return findings


def _release_split_toolchain_reader_is_pinned(workflow: str, body: str) -> bool:
    """Admit only the reviewed OIDC reader; scan all other raw credential inputs."""
    jobs = _jobs(workflow)
    if (set(jobs) != set(_split_release_runners(jobs))
            or len(_JOB_HEADER.findall(_jobs_text(workflow) or '')) != len(jobs)
            or _unparsed(workflow)
            or _events(workflow) != {'workflow_dispatch'}
            or _job_block(workflow, 'on') != _code(_release_split_dispatch(jobs))
            or _job_values(workflow, 'permissions') != ['contents: read']
            or _job_values(workflow, 'env') != ['PINEFORGE_REQUIRE_RELEASE_TAGS: "1"']
            or _job_values(workflow, 'defaults')
            or _release_split_job_findings('prebuilt-x86', body)):
        return False
    # The full job comparison above accounts for this one permission. Retain
    # strict scanning of inherited/raw secrets, environments and private keys.
    token_only_body = body.replace('      id-token: write\n', '', 1)
    return not _holds_credentials(workflow, token_only_body, strict=True)


def _release_split_workflow_findings(workflow: str) -> list[str]:
    jobs = _jobs(workflow)
    findings = []
    headers = _JOB_HEADER.findall(_jobs_text(workflow) or '')
    expected = list(_split_release_runners(jobs))
    if set(jobs) != set(expected) or len(headers) != len(jobs) or _unparsed(workflow):
        findings.append('release.yml split prebuilt must contain exactly '
                        f'{", ".join(expected[:-1])} and {expected[-1]} jobs')
    if (_events(workflow) != {'workflow_dispatch'}
            or _job_block(workflow, 'on') != _code(_release_split_dispatch(jobs))):
        findings.append('release.yml split prebuilt must retain exactly its workflow_dispatch '
                        'trigger and reviewed inputs')
    if (_events(workflow) != {'workflow_dispatch'}
            or _job_values(workflow, 'permissions') != ['contents: read']
            or _job_values(workflow, 'env') != ['PINEFORGE_REQUIRE_RELEASE_TAGS: "1"']
            or _job_values(workflow, 'defaults')):
        findings.append('release.yml split prebuilt must retain its read-only workflow permissions, '
                        'release-tag environment and default shell')
    for job in expected:
        findings += _release_split_job_findings(job, jobs.get(job, ''))
    auth_jobs = [job for job, body in jobs.items() for step in _steps(body)
                 for action in _step_values(step, 'uses')
                 if action.startswith('google-github-actions/auth@')]
    if auth_jobs != ['prebuilt-x86']:
        findings.append('release.yml Option C requires exactly one dedicated literal OIDC auth '
                        'step on x86 before private registry access')
    # Preserve the raw token-custody scan outside the two credential steps;
    # expressions also expand in comments outside parsed steps.
    outside_auth = workflow
    for name in ('Authenticate the dedicated toolchain reader',
                 'Log in to the private toolchain registry'):
        step = _step_named(_steps(jobs.get('prebuilt-x86', '')), '      - name: ' + name)
        if step:
            outside_auth = outside_auth.replace(step, '', 1)
    if re.search(r'toolchain-auth|REGISTRY_ACCESS_TOKEN|access_token|google-github-actions/auth@',
                 outside_auth):
        findings.append('release.yml Option C registry token must remain in the exact x86 '
                        'auth output and login step environment only')
    return findings


def release_prebuilt_workflow_findings(workflow: str) -> list[str]:
    """Pin artifact structure and its token-only admission surface."""
    if _release_split_requested(_jobs(workflow)):
        return _release_split_workflow_findings(workflow)
    prebuilt = _jobs(workflow).get('prebuilt', '')
    release = _jobs(workflow).get('release', '')
    notify = _jobs(workflow).get('notify-hub', '')
    hosted_release = (
        _job_values(release, 'runs-on', unquote=False) == [HOSTED_X86_RUNNER]
        and _job_values(notify, 'runs-on', unquote=False) == [HOSTED_X86_RUNNER])
    reviewed_steps = RELEASE_PREBUILT_STEPS if hosted_release else RELEASE_PREBUILT_LEGACY_STEPS
    findings = []
    jobs = _jobs(workflow)
    if (set(jobs) != {'release', 'prebuilt', 'notify-hub'}
            or len(_JOB_HEADER.findall(_jobs_text(workflow) or '')) != len(jobs)
            or _unparsed(workflow)):
        findings.append('release.yml prebuilt must retain exactly release, prebuilt and notify-hub jobs')
    if _job_values(prebuilt, 'needs') != ['release']:
        findings.append('release.yml prebuilt must retain needs: release before build')
    if _job_values(workflow, 'permissions') != ['contents: write']:
        findings.append('release.yml prebuilt must retain workflow permissions: contents: write')
    if _job_values(prebuilt, 'permissions') != ['contents: write']:
        findings.append('release.yml prebuilt must retain job permissions: contents: write')
    if _job_values(prebuilt, 'uses'):
        findings.append('release.yml prebuilt must not use a reusable workflow')
    if ([_code(step) for step in _steps(prebuilt)]
            != [_code(step) for step in _steps(reviewed_steps)]):
        finding = ('release.yml prebuilt must retain the credential-free Bookworm build, '
                   'ARM Eigen setup, all-library glibc gate and packed-archive consumer '
                   'before upload')
        if hosted_release:
            finding += '; the hosted form also pins its released-archive comparison'
        findings.append(finding)
    marker = "      - name: Check every staged library's glibc floor"
    gate = _step_named(_steps(prebuilt), marker)
    required_gate = _step_named(_steps(reviewed_steps), marker)
    # Compare raw physical lines in the named step. Removing blank/comment
    # lines before comparison can turn a disabled shell continuation into proof.
    if gate.rstrip('\n') != required_gate.rstrip('\n'):
        findings.append('release.yml prebuilt must retain the raw single-line all-library '
                        'glibc checker invocation and its run context')
    if (any(_job_values(prebuilt, key) for key in ('if', 'continue-on-error', 'defaults'))
            or _job_values(workflow, 'defaults')):
        findings.append('release.yml prebuilt must keep default success/failure and shell behavior')
    for scope in (workflow, prebuilt):
        values = _job_values(scope, 'env')
        block = _job_block(scope, 'env')
        # The mapping header `env:` is not a shell ENV binding. Inspect only
        # its children; duplicate, flow or expression mappings fail closed.
        if (len(values) > 1 or (values and not block)
                or re.search(r'''(?mi)^\s*['"]?(?:BASH_ENV|ENV|PATH|DOCKER_\w+|CMAKE_\w+|CC|CXX|'''
                             r'''CFLAGS|CXXFLAGS|LDFLAGS|GITHUB_\w+|RUNNER_\w+|STAGE_DIR|'''
                             r'''SOURCE_SHA|TRIPLE|ENGINE_TOOLCHAIN_IMAGE)['"]?\s*:''',
                             '\n'.join(block[1:]))):
            findings.append('release.yml prebuilt must not override toolchain, Docker or shared-path inputs')
            break
    return findings


# ci_release_gate.py's phase-1 exemption is bounded by this exact writer.
RELEASE_BUMP_PUBLISH_STEP = r'''      - name: Write bumped VERSION, commit, tag, push
        id: publish
        if: ${{ !inputs.dry_run }}
        env:
          NEXT:  ${{ steps.bump.outputs.next }}
          TAG:   ${{ steps.bump.outputs.tag }}
          RESET: ${{ steps.catalog.outputs.reset }}
        run: |
          set -euo pipefail
          printf '%s\n' "${NEXT}" > VERSION
          cp "${RESET}" docker/run_failure_codes_diff.json
          git add VERSION docker/run_failure_codes_diff.json
          git commit -m "chore(release): ${TAG}"
          git tag -a "${TAG}" -m "Release ${TAG}"
          python3 scripts/gen_run_failure_catalog_diff.py --check
          git push --atomic origin HEAD "${TAG}"
          echo "sha=$(git rev-parse HEAD)" >> "$GITHUB_OUTPUT"
'''

# The release App token must see bypass_actors on every branch ruleset.
# release-ruleset-probe.yml reports that visibility with the same token mint.
# The gate requires one active main pull_request ruleset whose own bypass list
# is exactly Integration 4105147 with bypass_mode always.
# The workflow's contents: write GITHUB_TOKEN cannot replace that credential.
RELEASE_GATE_STEP = r'''      - name: Refuse unless pineforge/verify and pineforge/parity are green
        id: gate
        env:
          GH_TOKEN: ${{ steps.app.outputs.token }}
          GITHUB_REPOSITORY: ${{ github.repository }}
          GITHUB_SHA: ${{ github.sha }}
          GITHUB_REF: ${{ github.ref }}
        run: |
          python3 scripts/ci_release_gate.py gate \
            --repo "${GITHUB_REPOSITORY}" --sha "${GITHUB_SHA}" --ref "${GITHUB_REF}"
'''

# This tiny release-class workflow has no writer or release-gate phases.
# Pin the complete executable shape so no extra token consumer can be hidden
# in a workflow/job environment, an additional step or an error override.
RELEASE_RULESETS_PROBE_WORKFLOW = '''name: Release ruleset probe

on:
  workflow_dispatch:

permissions:
  contents: read

jobs:
  authz:
    name: authz
    # Preflight pins executable workflow lines after removing comment-only lines.
    runs-on: ubuntu-24.04
    permissions: {}
    # No timeout-minutes: the owner's no-time-limits rule (check-no-time-limits refuses new ones).
    steps:
      - name: Only our own pull requests and our own events run CI
        env:
          EVENT: ${{ github.event_name }}
          REPO: ${{ github.repository }}
          HEAD_REPO: ${{ github.event.pull_request.head.repo.full_name }}
          HEAD_IS_FORK: ${{ github.event.pull_request.head.repo.fork }}
          ASSOCIATION: ${{ github.event.pull_request.author_association }}
          PR_AUTHOR: ${{ github.event.pull_request.user.login }}
          WR_HEAD_REPO: ${{ github.event.workflow_run.head_repository.full_name }}
          WR_ACTOR: ${{ github.event.workflow_run.triggering_actor.login }}
          GH_TOKEN: ${{ github.token }}   # read-only use: one permission lookup for workflow_run
          # Bot logins whose same-repository pull requests count as ours: dependabot[bot] (CI-DEPBOT A)
          # and the org's own GitHub App bot logins by name (space-separated), nothing else.
          ALLOWED_BOTS: "dependabot[bot] pineforge-app[bot]"
        run: |
          set -eu
          fail() { echo "::error title=authz::$1"; echo "authz: REFUSED: $1" >> "$GITHUB_STEP_SUMMARY"; exit 1; }
          case "$EVENT" in
            push|workflow_dispatch|schedule|merge_group|release|workflow_call|repository_dispatch)
              # Only someone with write access to this repository (or our App's token) can cause these
              # events; none of them runs pull-request code.
              ;;
            workflow_run)
              # bind identity to the triggering run and its re-runner.
              # These two App bots are fixed canon policy; ALLOWED_BOTS is PR-only.
              [ -n "${WR_HEAD_REPO:-}" ] || fail "workflow_run head repository is missing"
              [ -n "${WR_ACTOR:-}" ] || fail "workflow_run triggering actor is missing"
              [ "$WR_HEAD_REPO" = "$REPO" ] || fail "workflow_run head repository does not match this repository"
              case "$WR_ACTOR" in
                "pineforge-app[bot]"|"pineforge-ci-dispatcher[bot]") ;;
                *"[bot]") fail "workflow_run bot is not on the canon allowlist" ;;
                *)
                  perm=$(gh api "repos/$REPO/collaborators/$WR_ACTOR/permission" --jq .permission 2>/dev/null) || fail "workflow_run permission lookup failed"
                  case "$perm" in admin|maintain|write) ;; *) fail "workflow_run triggering actor does not have write permission" ;; esac ;;
              esac ;;
            pull_request)
              [ "$HEAD_REPO" = "$REPO" ] || fail "pull request from another repository (${HEAD_REPO:-unknown})"
              [ "$HEAD_IS_FORK" = "false" ] || fail "pull request from a fork"
              case "$ASSOCIATION" in
                OWNER|MEMBER|COLLABORATOR) ;;
                *)
                  case " $ALLOWED_BOTS " in
                    *" $PR_AUTHOR "*) ;;
                    *)
                      # A member whose org membership is private shows as CONTRIBUTOR: ask GitHub for the
                      # author's permission on this repository; anything but admin/maintain/write (or a
                      # failed call) refuses.
                      perm=$(gh api "repos/$REPO/collaborators/$PR_AUTHOR/permission" --jq .permission 2>/dev/null || echo none)
                      case "$perm" in admin|maintain|write) ;; *) fail "author ${PR_AUTHOR:-unknown} (${ASSOCIATION:-NONE}) has permission '$perm', not write, and is not an allowlisted bot" ;; esac ;;
                  esac ;;
              esac ;;
            *) fail "event $EVENT does not run CI (pull_request_target and other events are not allowed)" ;;
          esac
          echo "authz: allowed ($EVENT${PR_AUTHOR:+ by $PR_AUTHOR})" >> "$GITHUB_STEP_SUMMARY"

  probe:
    needs: [authz]
    runs-on: ubuntu-24.04
    environment: release
    steps:
      - name: Refuse a dispatch ref other than main
        env:
          REF: ${{ github.ref }}
        run: |
          set -euo pipefail
          fail() { echo "::error title=rulesets-probe::$1"; echo "rulesets-probe: REFUSED: $1" >> "$GITHUB_STEP_SUMMARY"; exit 1; }
          [ "$REF" = refs/heads/main ] || fail "release ruleset probe requires refs/heads/main"

      - name: Mint org App token
        id: app
        uses: actions/create-github-app-token@d72941d797fd3113feb6b93fd0dec494b13a2547 # v1.12.0
        with:
          app-id: ${{ secrets.PINEFORGE_APP_ID }}
          private-key: ${{ secrets.PINEFORGE_APP_PRIVATE_KEY }}
          owner: ${{ github.repository_owner }}
          repositories: pineforge-engine

      - name: Checkout
        if: ${{ needs.authz.result == 'success' }}
        uses: actions/checkout@11d5960a326750d5838078e36cf38b85af677262 # v4.4.0
        with:
          persist-credentials: false

      - name: Probe release ruleset barrier
        if: ${{ needs.authz.result == 'success' }}
        env:
          GH_TOKEN: ${{ steps.app.outputs.token }}
        run: python3 scripts/ci_release_gate.py rulesets-probe --repo "${GITHUB_REPOSITORY}"
'''


def release_rulesets_probe_workflow_findings(workflow: str, release: str) -> list[str]:
    steps = _steps(_jobs(workflow).get('probe', ''))
    expected = _steps(_jobs(RELEASE_RULESETS_PROBE_WORKFLOW)['probe'])
    findings = []
    if not steps or _code(steps[0]) != _code(expected[0]):
        findings.append('release-ruleset-probe.yml probe must refuse a dispatch ref other than '
                        'refs/heads/main as its first step before minting the App token or checkout')
    probe_app = _step_named(steps, '      - name: Mint org App token')
    release_app = _step_named(_steps(_jobs(release).get('release', '')),
                             '      - name: Mint org App token')
    if (_code(workflow) != _code(RELEASE_RULESETS_PROBE_WORKFLOW)
            or _code(probe_app) != _code(release_app)):
        findings.append('release-ruleset-probe.yml must keep the dispatch-only read-only probe '
                        'with the same release App token')
    return findings


def release_bump_workflow_findings(workflow: str) -> list[str]:
    steps = _steps(_jobs(workflow).get('release', ''))
    publish = _step_named(steps, '      - name: Write bumped VERSION, commit, tag, push')
    findings = []
    if _code(publish) != _code(RELEASE_BUMP_PUBLISH_STEP):
        findings.append('release.yml must keep the exact two-file release bump writer, '
                        'commit and atomic push')
    gate = _step_named(steps, '      - name: Refuse unless pineforge/verify and pineforge/parity are green')
    if _code(gate) != _code(RELEASE_GATE_STEP):
        findings.append('release.yml must keep the unconditional release gate '
                        'with its release App token '
                        'for the App-only main pull_request barrier')
    app = _step_named(steps, '      - name: Mint org App token')
    checkout = _step_named(steps, '      - name: Checkout (full history)')
    if (_step_values(app, 'id') != ['app']
            or _step_values(app, 'uses') != ['actions/create-github-app-token@d72941d797fd3113feb6b93fd0dec494b13a2547']
            or _step_block(app, 'with') != [
                '        with:',
                '          app-id: ${{ secrets.PINEFORGE_APP_ID }}',
                '          private-key: ${{ secrets.PINEFORGE_APP_PRIVATE_KEY }}',
                '          owner: ${{ github.repository_owner }}',
                '          repositories: pineforge-engine']
            or _step_values(checkout, 'uses') != ['actions/checkout@11d5960a326750d5838078e36cf38b85af677262']
            or _step_block(checkout, 'with') != [
                '        with:', '          fetch-depth: 0',
                '          token: ${{ steps.app.outputs.token }}']):
        findings.append('release.yml bump push must use the release App installation token')
    return findings


def fast_rows(cmake: str) -> list[str]:
    """Read the single CMake population; no duplicate Python list of rows."""
    blocks = re.findall(r'^set\(PINEFORGE_PR_FAST_TESTS\n(.*?)^\)', cmake,
                        re.MULTILINE | re.DOTALL)
    if len(blocks) != 1:
        raise ValueError('expected one PINEFORGE_PR_FAST_TESTS list')
    rows = [line.strip() for line in blocks[0].splitlines() if line.strip()]
    if (not rows or len(rows) != len(set(rows))
            or any(not re.fullmatch(r'test_[A-Za-z0-9_]+', row) for row in rows)):
        raise ValueError('fast rows must be unique executable test names')
    return rows


def _needs(body: str) -> list[str]:
    values = _job_values(body, 'needs')
    if len(values) != 1:
        return []
    value = values[0]
    if re.fullmatch(r'[A-Za-z_][A-Za-z0-9_-]*', value):
        return [value]
    if re.fullmatch(r'\[\s*[A-Za-z_][A-Za-z0-9_-]*(?:\s*,\s*[A-Za-z_][A-Za-z0-9_-]*)*\s*\]', value):
        return [part.strip() for part in value[1:-1].split(',')]
    return []


def authz_workflow_findings(workflow: str, name: str, aggregate: str) -> list[str]:
    """Bind scoped workflows to the frozen canon before any repository code."""
    workflow = without_corpus_key(name, workflow)
    findings = []
    jobs = _jobs(workflow)
    authz = jobs.get('authz', '')
    steps = _steps(authz)
    step = steps[0].rstrip('\n') + '\n' if len(steps) == 1 else ''
    if (not jobs or next(iter(jobs)) != 'authz'
            or not authz.startswith('\n' + _authz_header(name))
            or _job_values(authz, 'name') != ['authz']
            or _job_values(authz, 'permissions') != ['{}']
            or any(_job_values(authz, key) for key in ('needs', 'if', 'env', 'uses', 'strategy'))
            or hashlib.sha256(step.encode()).hexdigest() != AUTHZ_STEP_SHA256):
        findings.append(f'{name} must start with the verbatim canon authz job')
    events = _events(workflow)
    if events is None or 'pull_request_target' in events:
        findings.append(f'{name} must use readable events without pull_request_target')
    pr = re.search(r'(?m)^  pull_request:[^\n]*(?:\n(?:    [^\n]*|[ \t]*))*', workflow)
    if name == 'ci.yml' and (not pr or pr[0].strip() != (
            'pull_request:\n'
            '    # LB-387: suite jobs skip on a draft PR (the required aggregate then fails, never passes);\n'
            '    # ready_for_review starts the full run when the PR is marked ready.\n'
            '    # converted_to_draft re-runs the workflow so its failing aggregate supersedes the earlier ready run.\n'
            '    types: [opened, synchronize, reopened, ready_for_review, converted_to_draft]')):
        findings.append('ci.yml must run on every pull_request without event filters')
    if _job_values(workflow, 'permissions') != ['contents: read']:
        findings.append(f'{name} must retain contents: read workflow permissions')
    for job, body in jobs.items():
        if job != 'authz' and 'authz' not in _needs(body):
            findings.append(f'{name} job {job} must need authz')
        code = '\n'.join(_code(body))
        steps = _steps(body)
        api_reader = (name == 'ci.yml' and job in ('changes', 'build-gate')
                      and sum(_code(step) == _code(GITHUB_ONLY_STEP) for step in steps) == 1)
        # The exact inline reader gets a read-only PR token; no other step or
        # job gains a token exception from the new path class.
        credential_code = (code.replace('\n'.join(_code(GITHUB_ONLY_STEP)), '', 1)
                           if api_reader else code)
        inherited_env = '\n'.join(_job_values(workflow, 'env'))
        if (_holds_credentials(workflow, body)
                or _job_values(body, 'secrets')
                or re.search(r'\bsecrets\s*[.\[]', code + '\n' + inherited_env)
                or (job != 'authz' and re.search(r'\bgithub\s*\.\s*token\b', credential_code))):
            findings.append(f'{name} job {job} must carry no secrets, tokens or environment')
        allowed_permissions = (['contents: read pull-requests: read'],) if api_reader else ([], ['contents: read'])
        if job != 'authz' and _job_values(body, 'permissions') not in allowed_permissions:
            findings.append(f'{name} job {job} must inherit or set only contents: read')
        steps = _steps(body)
        status_function = job != 'authz' and any(
            _STATUS_FUNCTION.search(value) for value in _job_values(body, 'if'))
        # Reusable workflow callers cannot declare steps; their job conditions
        # are pinned separately. Every inline job with a status function refuses first.
        if (status_function and not _job_values(body, 'uses')
                and (not steps or _code(steps[0]) != _code(AUTHZ_REFUSE_STEP))):
            findings.append(f'{name} job {job} with a status function must refuse authz first')
        for step in steps:
            uses = _step_values(step, 'uses')
            checkout = any(value.startswith('actions/checkout@') for value in uses)
            if checkout and '          persist-credentials: false' not in _code(step):
                findings.append(f'{name} job {job} must disable checkout credential persistence')
            # Explicit status functions bypass GitHub's implicit success() guard.
            # Repository steps need their own positive authz condition as well.
            repository_step = (checkout or any(value.startswith('./') for value in uses)
                               or any('scripts/' in value for value in _step_values(step, 'run')))
            positive_guards = ([AUTHZ_SUCCESS], [AUTHZ_ALWAYS])
            if (name == 'ci.yml' and job == 'build'
                    and '      - name: Install the CTest pytest runner' in _code(step)):
                positive_guards += ([AUTHZ_FULL_SUCCESS],)
            if (status_function and repository_step
                    and _step_values(step, 'if') not in positive_guards):
                findings.append(f'{name} job {job} must guard repository steps on authz success')
    gate = jobs.get(aggregate, '')
    gate_steps = _steps(gate)
    if (_job_values(gate, 'if') not in (['always()'], ['${{ always() }}'])
            or len(gate_steps) != (3 if name == 'ci.yml' else 2)
            or _code(gate_steps[0]) != _code(AUTHZ_REFUSE_STEP)
            or _step_values(gate_steps[-1], 'if')):
        findings.append(f'{name} {aggregate} must always run and refuse authz first')
    return findings


# Corpus needs persisted checkout credentials for its HTTPS submodule clone,
# and docs deploys with Cloudflare secrets: the full authz contract forbids both.
def gated_workflow_findings(workflow: str, name: str) -> list[str]:
    """Pin canon authz and each hosted/fleet dependant without those restrictions."""
    findings = []
    jobs = _jobs(workflow)
    authz = jobs.get('authz', '')
    steps = _steps(authz)
    step = steps[0].rstrip('\n') + '\n' if len(steps) == 1 else ''
    if (not jobs or _unparsed(workflow) or next(iter(jobs)) != 'authz'
            or not authz.startswith('\n' + _authz_header(name))
            # Extra job keys such as continue-on-error can bypass refusal
            # without changing either the header or the single step's hash.
            or _code(authz) != _code(_authz_header(name)) + ['    steps:'] + _code(step)
            or _job_values(authz, 'name') != ['authz']
            or _job_values(authz, 'permissions') != ['{}']
            or any(_job_values(authz, key) for key in ('needs', 'if', 'env', 'uses', 'strategy'))
            or hashlib.sha256(step.encode()).hexdigest() != AUTHZ_STEP_SHA256):
        findings.append(f'{name} must start with the verbatim canon authz job')
    events = _events(workflow)
    if events is None or 'pull_request_target' in events:
        findings.append(f'{name} must use readable events without pull_request_target')
    for job, body in jobs.items():
        if job != 'authz' and 'authz' not in _needs(body):
            findings.append(f'{name} job {job} must need authz')
        # Literal arrays may differ in whitespace; quoted JSON scalars and
        # expressions cannot stand in for the fleet's two scheduler labels.
        runners = _job_values(body, 'runs-on', unquote=False)
        runner = HOSTED_JOB_RUNNERS.get(name, {}).get(job, _workflow_runner(workflow))
        if [_runner_value(value) for value in runners] != [_runner_value(runner)]:
            findings.append(f'{name} job {job} must run on {runner}')
    return findings


def corpus_parity_trigger_findings(parity: str) -> list[str]:
    """Keep full parity off pull requests, including reusable-workflow callers."""
    findings = []
    key = _ON_KEY.search(parity)
    events = parity[key.end():] if key else ''
    after = re.search(r'^[^\s#]', events, re.MULTILINE)
    events = events[:after.start()] if after else events
    # _events ignores comments; refuse commented-out trigger keys as well.
    # No schedule: every CI round fits 15 minutes, and the full parity runs as
    # the lab's parity step before every merge; a manual dispatch can still run it.
    if (_events(parity) != {'workflow_dispatch', 'workflow_call'}
            or re.search(r'(?m)^[ \t]*#[ \t]*[\'"]?[a-z_]+[\'"]?[ \t]*:', events)):
        findings.append('corpus-parity.yml must retain exactly workflow_dispatch '
                        'and workflow_call without commented-out triggers')
    # Compare canonically: a substring test would accept `... || true`.
    conditions = _job_values(_jobs(parity).get('corpus-parity', ''), 'if')
    canonical = [re.sub(r'\s+', '', condition) for condition in conditions]
    if canonical != ["inputs.mode!='subset'&&github.event_name!='pull_request'"]:
        findings.append('corpus-parity.yml job corpus-parity must exclude pull_request callers')
    return findings


def native_workflow_findings(native: str, curl_action: str | None = None) -> list[str]:
    findings = authz_workflow_findings(native, 'native-live.yml', 'native-live-gate')
    if _events(native) != {'workflow_call', 'workflow_dispatch'}:
        findings.append('native-live.yml must retain only workflow_call and workflow_dispatch')
    jobs = _jobs(native)
    job, gate = jobs.get('native-live', ''), jobs.get('native-live-gate', '')
    shards, aggregate = jobs.get('native-live-shards', ''), jobs.get('native-live-native', '')
    if (not _native_runner_matrix('native-live.yml', 'native-live', job)
            or _needs(job) != ['authz'] or _job_values(job, 'if')
            or _job_values(job, 'continue-on-error')
            or _job_values(job, 'name') != ['native-live (${{ matrix.profile }})']):
        findings.append('native-live must run both independent sanitizer profiles with fail-fast false, '
                        'the platform job maximum and no per-run budget')
    if (_job_block(shards, 'strategy') != _code(NATIVE_SHARD_STRATEGY)
            or _needs(shards) != ['authz'] or _job_values(shards, 'if')
            or _job_values(shards, 'continue-on-error')
            or _job_values(shards, 'name') != ['native-live-shard (${{ matrix.profile }}, ${{ matrix.shard }}/4)']):
        findings.append('native-live-shards must run exactly native shards 1..4 with fail-fast false')
    aggregate_steps = _steps(aggregate)
    if (_needs(aggregate) != ['authz', 'native-live-shards']
            or _job_values(aggregate, 'name') != ['native-live (native)']
            or _job_values(aggregate, 'if') != ['always()']
            or _job_values(aggregate, 'continue-on-error')
            or len(aggregate_steps) != 2
            or _code(aggregate_steps[0]) != _code(AUTHZ_REFUSE_STEP)
            or _code(aggregate_steps[-1]) != _code(NATIVE_SHARD_GATE_STEP)):
        findings.append('native-live-native must fail unless all four native shard proofs succeed')
    gate_steps = _steps(gate)
    if (set(jobs) != {'authz', 'native-live', 'native-live-shards', 'native-live-native', 'native-live-gate'}
            or _needs(gate) != ['authz', 'native-live', 'native-live-native']
            or _job_values(gate, 'if') != ['always()']
            or _job_values(gate, 'continue-on-error')
            or len(gate_steps) != 2
            or _code(gate_steps[-1]) != _code(NATIVE_GATE_STEP)):
        findings.append('native-live-gate must fail unless every profile succeeds')
    shard_steps = _steps(shards)
    proof = _step_named(shard_steps, '        id: shard-proof')
    outputs = ['    outputs:'] + [
        f'      shard_{index}: ${{{{ steps.shard-proof.outputs.shard_{index} }}}}' for index in range(1, 5)]
    if (_job_block(shards, 'outputs') != outputs
            or _code(proof) != _code(NATIVE_SHARD_PROOF_STEP)
            or not shard_steps or proof != shard_steps[-1]):
        findings.append('native-live-shards must publish each successful verifier summary under its own shard output')
    for event in ('workflow_call', 'workflow_dispatch'):
        block = native.split(f'  {event}:\n', 1)[-1]
        block = re.split(r'(?m)^  [a-z_]+:|^\S', block, maxsplit=1)[0]
        cold = re.search(r'(?m)^      cold_cache:\n(.*?)(?=^      \w|\Z)', block, re.DOTALL)
        if (not cold or '        type: boolean' not in _code(cold[1])
                or '        default: false' not in _code(cold[1])):
            findings.append(f'native-live {event} must default cold_cache to false')
    exclusion_input = re.search(r'(?m)^      exclude_slow:\n(.*?)(?=^      \w|^  \w|\Z)',
                                native, re.DOTALL)
    if (not exclusion_input or '        type: boolean' not in _code(exclusion_input[1])
            or '        default: false' not in _code(exclusion_input[1])):
        findings.append('native-live exclude_slow must default to the full row set')
    if ('permissions:\n  contents: read\n' not in native
            or '  PINEFORGE_REQUIRE_RELEASE_TAGS: "1"' not in _code(native)):
        findings.append('native-live must retain read-only permissions and required release tags')
    for name, sharded in (('native-live', False), ('native-live-shards', True)):
        findings += _native_profile_job_findings(jobs.get(name, ''), name, sharded=sharded)
    if curl_action is not None:
        action_steps = _steps(curl_action, 4)
        metadata = _step_named(action_steps, '      id: dependencies')
        built = _step_named(action_steps, '      id: curl-build')
        if 'actions/cache' in curl_action or re.search(r'(?m)^\s*cache\s*:', curl_action):
            findings.append('pinned curl must build cold without an Actions cache')
        if (len(action_steps) != 2 or not metadata or not built
                or _step_values(metadata, 'if') or _step_values(built, 'if')
                or _step_values(built, 'run') != ['bash scripts/build_live_curl.sh build-native-deps 4']
                or 'bash scripts/build_live_curl.sh --metadata >> "$GITHUB_OUTPUT"' not in metadata
                or '        CURL_CACHE_HIT: "false"' not in _code(built)
                or '    value: ${{ steps.dependencies.outputs.curl-dir }}' not in _code(curl_action)
                or 'echo "curl-dir=${GITHUB_WORKSPACE}/build-native-deps/curl-install/lib/cmake/CURL" >> "$GITHUB_OUTPUT"' not in metadata
                or 'steps.curl-cache' in curl_action or '  cache-hit:' in curl_action):
            findings.append('pinned curl must always build the checksum-pinned dependency and publish curl-dir')
    return findings


def post_smoke_workflow_findings(jobs: dict[str, str]) -> list[str]:
    """ci-post's smoke legs: the PR smoke target and the whole fast label, cold, on the named machine."""
    findings = []
    for job, (platform, machine) in SMOKE_JOBS.items():
        body = jobs.get(job, '')
        steps = _steps(body)
        if ('actions/cache' in body
                or re.search(r'(?m)^\s*cache\s*:', body)):
            findings.append(f'{job} must build cold without an Actions cache')
        arch = 'arm64' if machine == 'aarch64' else 'amd64'
        # Exactly these steps, in this order: an added step is added wall time, and
        # the machine guard must run before the checkout.
        names = ('Refuse an unauthorised run before anything else',
                 f'Require the {arch} machine', 'Checkout the exact workflow head',
                 'Set up Python', 'Install dependencies', 'Verify ${{ matrix.build_type }} smoke')
        if [_step_values(step, 'name') for step in steps] != [[name] for name in names]:
            findings.append(f'{job} must keep exactly its six smoke steps, in order')
        install = _step_named(steps, '      - name: Install dependencies')
        if (_step_values(install, 'run') != [SMOKE_INSTALL_RUN]
                or _step_values(install, 'if') != [AUTHZ_SUCCESS]):
            findings.append(f'{job} must install only its smoke dependencies')
        guard = _step_named(steps, f'      - name: Require the {arch} machine')
        if (_step_values(guard, 'run') != [f'| test "$(uname -m)" = {machine}']
                or _step_values(guard, 'if') != [AUTHZ_SUCCESS]):
            findings.append(f'{job} must fail unless the machine is {machine} ({platform})')
        verify = _step_named(steps, '      - name: Verify ${{ matrix.build_type }} smoke')
        if (_step_values(verify, 'run') != [SMOKE_VERIFY_RUN]
                or _step_block(verify, 'env') != ['        env:',
                                                  '          BUILD_TYPE: ${{ matrix.build_type }}']
                or _step_values(verify, 'if') != [AUTHZ_SUCCESS]
                or _counted_text(body).count('scripts/ci_verify.py') != 0
                or _counted_text(body).count('ctest --test-dir') != 1):
            findings.append(f'{job} must build pineforge_pr_smoke and run the whole fast label '
                            'for its matrix build type')
        if any(_CONTINUE_ON_ERROR.match(line) for line in _code(body)):
            findings.append(f'{job} must not continue on error')
    body = jobs.get('sanitizers', '')
    if ('actions/cache' in body
            or re.search(r'(?m)^\s*cache\s*:', body)):
        findings.append('sanitizers must build cold without an Actions cache')
    names = ('Refuse an unauthorised run before anything else', 'Checkout the exact workflow head',
             'Set up Python', 'Install dependencies', 'Verify the sanitizer smoke')
    if [_step_values(step, 'name') for step in _steps(body)] != [[name] for name in names]:
        findings.append('sanitizers must keep exactly its five smoke steps, in order')
    install = _step_named(_steps(body), '      - name: Install dependencies')
    if (_step_values(install, 'run') != [SMOKE_INSTALL_RUN]
            or _step_values(install, 'if') != [AUTHZ_SUCCESS]):
        findings.append('sanitizers must install only its smoke dependencies')
    verify = _step_named(_steps(body), '      - name: Verify the sanitizer smoke')
    if (_step_values(verify, 'run') != [SANITIZER_SMOKE_RUN]
            or _step_block(verify, 'env') != ['        env:', *SANITIZER_SMOKE_ENV]
            or _step_values(verify, 'if') != [AUTHZ_SUCCESS]
            or _counted_text(body).count('scripts/ci_verify.py') != 0
            or _counted_text(body).count('ctest --test-dir') != 1):
        findings.append('sanitizers must run the ASan and UBSan smoke with the full profile\'s '
                        'flags and run options')
    if any(_CONTINUE_ON_ERROR.match(line) for line in _code(body)):
        findings.append('sanitizers must not continue on error')
    return findings


def _native_profile_job_findings(job: str, name: str, *, sharded: bool) -> list[str]:
    findings = []
    steps = _steps(job)
    verify = _step_named(steps, '        id: verify')
    curl = _step_named(steps, '        id: curl-deps')
    collect = _step_named(steps, '      - name: Stage and summarize diagnostics')
    upload = _step_named(steps, '      - name: Retain CI diagnostics')
    if ('actions/cache' in job
            or re.search(r'(?m)^\s*cache\s*:', job)):
        findings.append(f'{name} must build cold without an Actions cache')
    if (_step_values(curl, 'uses') != ['./.github/actions/setup-live-curl']
            or _step_block(curl, 'with') or _step_values(curl, 'if')):
        findings.append('every native profile must use pinned curl without cache inputs or conditions')
    if 'ccache --zero-stats' not in job:
        findings.append(f'{name} must reset compiler statistics before verification')
    command = _verify_step_commands(verify)
    expected = ('python3 scripts/ci_verify.py ${{ matrix.profile }} '
                '--build-dir ${{ matrix.build_dir }} ' + f'--jobs {CORES} '
                '--generator Ninja --curl-dir "${{ steps.curl-deps.outputs.curl-dir }}" '
                '--ccache')
    if sharded:
        expected += ' --require-websocket ' + NATIVE_EXCLUSION + ' --ctest-shard ${{ matrix.shard }}/4'
    if (command != [expected]
            or _step_values(verify, 'if')
            or _step_values(verify, 'timeout-minutes')
            or job.count('--exclude-label') != int(sharded) or job.count('scripts/ci_verify.py ') != 1):
        findings.append(f'{name} must verify each full profile with no step deadline or timeout flag and '
                        'native-only PR exclusion')
    artifact = 'ci-diagnostics-native-live-${{ matrix.profile }}'
    if sharded:
        artifact += '-${{ matrix.shard }}of4'
    if (_step_values(collect, 'if') != ['always()']
            or _step_values(upload, 'if') != ['always()']
            or '--build-dir ${{ matrix.build_dir }} --profile ${{ matrix.profile }}' not in collect
            or f'          name: {artifact}' not in _code(upload)
            or '          COLD_CACHE: ${{ inputs.cold_cache }}' not in _code(collect)
            or '          fetch-depth: 0' not in _code(job)
            or '          persist-credentials: false' not in _code(job)):
        findings.append(f'{name} must retain per-profile diagnostics on failure and preserve safe full checkout')
    return findings


def native_x86_job_findings(job: str, name: str, *, pr: bool) -> list[str]:
    """Require the ordinary native x86 build job and its failure evidence."""
    if not job:
        return [f'{name} {NATIVE_X86_JOB} must contain the required native x86 GNU 13.3.0 job']

    findings = []
    expected_needs = ['admit'] if pr else ['authz']
    # gke_admit_workflow_findings pairs the docs-only if with its result step.
    expected_ifs = ([[NATIVE_X86_PR_IF], [NATIVE_X86_PR_DOCS_SKIP_IF]] if pr
                    else [[AUTHZ_ALWAYS]])
    if (_needs(job) != expected_needs or _job_values(job, 'if') not in expected_ifs):
        findings.append(f'{name} {NATIVE_X86_JOB} must start after its admission gate '
                        'and run on every admitted path')
    expected_permissions = ['{contents: read}'] if pr else ['contents: read']
    if (_job_values(job, 'runs-on') != [HOSTED_X86_RUNNER]
            or _job_values(job, 'permissions') != expected_permissions):
        findings.append(f'{name} {NATIVE_X86_JOB} must use the hosted x86 runner '
                        'with read-only contents')
    if (_job_values(job, 'name') or any(_job_values(job, key) for key in (
            'strategy', 'uses', 'container', 'services', 'environment', 'env',
            'timeout-minutes'))):
        findings.append(f'{name} {NATIVE_X86_JOB} must remain one ordinary fixed build job')

    steps = _steps(job)
    checkout_name = 'Checkout the admitted head' if pr else 'Checkout the exact workflow head'
    expected_names = ([checkout_name,
                       NATIVE_X86_BUILD_STEP.removeprefix('      - name: '),
                       NATIVE_X86_ARTIFACT_STEP.removeprefix('      - name: ')] if pr else [
                           'Refuse an unauthorised run before anything else',
                           checkout_name,
                           NATIVE_X86_BUILD_STEP.removeprefix('      - name: '),
                           NATIVE_X86_ARTIFACT_STEP.removeprefix('      - name: ')])
    if [_step_values(step, 'name') for step in steps] != [[name] for name in expected_names]:
        findings.append(f'{name} {NATIVE_X86_JOB} must keep checkout, real build and '
                        'failure artifact steps in order')

    if not pr and (not steps or _code(steps[0]) != _code(AUTHZ_REFUSE_STEP)):
        findings.append(f'{name} {NATIVE_X86_JOB} must refuse an unauthorised run first')
    checkout = _step_named(steps, f'      - name: {checkout_name}')
    checkout_inputs = '\n'.join(_step_block(checkout, 'with')[1:])
    checkout_ref = ('${{ needs.admit.outputs.head_sha }}' if pr
                    else '${{ github.sha }}')
    checkout_if = [] if pr else [AUTHZ_SUCCESS]
    if (_step_values(checkout, 'uses') != [
            'actions/checkout@11d5960a326750d5838078e36cf38b85af677262']
            or _step_values(checkout, 'if') != checkout_if
            or _job_values(checkout_inputs, 'repository') != ['${{ github.repository }}']
            or _job_values(checkout_inputs, 'ref') != [checkout_ref]
            or _job_values(checkout_inputs, 'fetch-depth') != ['0']
            or _job_values(checkout_inputs, 'persist-credentials') != ['false']):
        findings.append(f'{name} {NATIVE_X86_JOB} must checkout its exact head '
                        'with persisted credentials disabled')

    build = _step_named(steps, NATIVE_X86_BUILD_STEP)
    if (_step_values(build, 'run') != [NATIVE_X86_RUN]
            or _step_values(build, 'if') != ([] if pr else [AUTHZ_SUCCESS])
            or any(_step_values(build, key) for key in (
                'uses', 'env', 'shell', 'working-directory', 'continue-on-error',
                'timeout-minutes'))):
        findings.append(f'{name} {NATIVE_X86_JOB} must invoke the full native x86 '
                        'helper with the runner parallelism input')

    artifact = _step_named(steps, NATIVE_X86_ARTIFACT_STEP)
    artifact_inputs = '\n'.join(_step_block(artifact, 'with')[1:])
    artifact_name = 'gke-pr-native-x86-gcc133' if pr else 'ci-post-native-x86-gcc133'
    if (_step_values(artifact, 'if') != ['always()']
            or _step_values(artifact, 'uses') != [NATIVE_X86_UPLOAD]
            or _job_values(artifact_inputs, 'name') != [artifact_name]
            or _job_values(artifact_inputs, 'path') != [NATIVE_X86_ARTIFACT_DIR + '/']
            or _job_values(artifact_inputs, 'if-no-files-found') != ['warn']):
        findings.append(f'{name} {NATIVE_X86_JOB} must retain helper logs and evidence '
                        'after every build result')
    return list(dict.fromkeys(findings))


def pipeline_workflow_findings(workflow: str, name: str, *, pr: bool) -> list[str]:
    """Pin each pipeline's actual jobs, dependencies, commands and aggregate."""
    workflow = without_corpus_key(name, workflow)
    findings = authz_workflow_findings(workflow, name, 'build-gate')
    events = CI_EVENTS if pr else POST_CI_EVENTS
    if _job_block(workflow, 'on') != _code(events):
        findings.append(f'{name} must keep its exact {"unfiltered PR" if pr else "main push, nightly and manual"} triggers')
    if pr and _job_block(workflow, 'concurrency') != _code(CI_CONCURRENCY):
        findings.append('ci.yml must keep its exact draft and ready concurrency groups')
    jobs = _jobs(workflow)
    proofs = PR_PROOF_JOBS if pr else POST_PROOF_JOBS
    expected_jobs = {'authz', 'changes', 'preflight', *proofs, 'build-gate'}
    findings += [f'{name} is missing job {job}' for job in sorted(expected_jobs - jobs.keys())]
    if set(jobs) - expected_jobs:
        findings.append(f'{name} must keep only its pinned {"PR" if pr else "full-event"} jobs')
    named_jobs = {'authz', 'build', 'build-arm', 'build-gate'}
    if not pr:
        named_jobs.update(SMOKE_JOBS)
    for job in expected_jobs - named_jobs:
        if _job_values(jobs.get(job, ''), 'name'):
            findings.append(f'{job} must keep its default check name')
    changes = jobs.get('changes', '')
    if _needs(changes) != ['authz'] or _job_values(changes, 'if'):
        findings.append('changes must start after authz on every run')
    if pr and ('      github_only: ${{ steps.github-only.outputs.github_only }}\n' not in changes
               or not any(_code(step) == _code(GITHUB_ONLY_STEP) for step in _steps(changes))):
        findings.append('changes must publish the event-bound GitHub-only PR scheduling hint')
    if ('      docs_only: ${{ steps.classify.outputs.docs_only }}\n' not in changes
            or CLASSIFY_STEP not in changes + '\n'):
        findings.append("changes must publish the base's scripts/ci_docs_only.py answer, exactly")
    preflight = jobs.get('preflight', '')
    if (sorted(_needs(preflight)) != ['authz', 'changes']
            or _job_values(preflight, 'if') != [PREFLIGHT_IF if pr else AUTHZ_ALWAYS]):
        findings.append('preflight must follow authz and changes and run even if classification fails')
    steps = _steps(preflight)
    verify = _step_named(steps, '      - name: Verify workflow wiring and source guards')
    tier = PREFLIGHT_TIER if pr else 'fast'
    if (_step_values(verify, 'run') != [
            f'python3 scripts/ci_preflight.py --output-dir build-ci-preflight --tier {tier}']
            or _step_values(verify, 'if') != [AUTHZ_SUCCESS]):
        findings.append('preflight must invoke only its fast stage plan')
    linters = _step_named(steps, '      - name: Install workflow linters')
    if (len(steps) != 5 or [_step_values(step, 'uses') for step in steps] != [
            [], ['actions/checkout@11d5960a326750d5838078e36cf38b85af677262'], [], [], ['actions/upload-artifact@ea165f8d65b6e75b540449e92b4886f43607fa02']]
            or _step_values(linters, 'run') != [PREFLIGHT_LINTER_RUN]
            or any(_step_values(step, 'run') for step in steps if _step_values(step, 'uses'))):
        findings.append('preflight must keep only checkout, linters, fast checks and diagnostics')
    for job in proofs.keys():
        body = jobs.get(job, '')
        always_job = not pr and job in POST_ALWAYS_JOBS
        expected_needs = ['authz'] if always_job else ['authz', 'changes']
        expected_if = AUTHZ_ALWAYS if always_job else (
            GITHUB_ONLY_SKIP if pr else DOCS_ONLY_SKIP)
        if (sorted(_needs(body)) != expected_needs
                or _job_values(body, 'if') != [expected_if]):
            findings.append(f'{job} must start alongside preflight, after authz and changes, '
                            'and skip only its classified path policy')
    gate = jobs.get('build-gate', '')
    dependencies = expected_jobs - {'build-gate'}
    if (set(_needs(gate)) != dependencies or len(_needs(gate)) != len(dependencies)
            or _job_values(gate, 'if') != ['always()'] or _job_values(gate, 'name') != ['build']):
        findings.append('build-gate must aggregate authz, every proof job, preflight and changes')
    for job in dependencies:
        variable = (proofs[job] if job in proofs else
                    {'authz': 'AUTHZ_RESULT', 'changes': 'CHANGES_RESULT',
                     'preflight': 'PREFLIGHT_RESULT'}[job])
        if f'{variable}: ${{{{ needs.{job}.result }}}}' not in gate:
            findings.append(f'build-gate must read the result of {job}')
    if 'DOCS_ONLY: ${{ needs.changes.outputs.docs_only }}' not in gate:
        findings.append("build-gate must read changes' docs_only answer")
    if '[[ "$AUTHZ_RESULT" == "success" && "$CHANGES_RESULT" == "success" ]]' not in gate:
        findings.append('build-gate must require authz and changes success')
    if '[[ "$PREFLIGHT_RESULT" == "success" ]]' not in gate or 'passed "$PREFLIGHT_RESULT"' in gate:
        findings.append('build-gate must require preflight success')
    for job, variable in proofs.items():
        if not pr and job in POST_ALWAYS_JOBS:
            if f'[[ "${variable}" == "success" ]]' not in gate:
                findings.append(f'build-gate must require {job} success on every event')
        elif f'passed "${variable}"' not in gate:
            findings.append(f'build-gate must require {job} success or a docs-only skip')
    gate_steps = _steps(gate)
    if pr and (len(gate_steps) != 3 or _code(gate_steps[1]) != _code(GITHUB_ONLY_STEP)
               or 'needs.changes.outputs.github_only' in gate):
        findings.append('build-gate must independently read the event-bound PR diff before accepting skips')
    if not gate_steps or _code(gate_steps[-1]) != _code(GATE_STEP if pr else POST_GATE_STEP):
        findings.append('build-gate must keep the exact result policy: success or a classified docs-only skip')
    if not pr:
        findings += native_x86_job_findings(jobs.get(NATIVE_X86_JOB, ''), name, pr=False)
        findings += post_smoke_workflow_findings(jobs)
    for job in (('build',) if pr else ()):
        build = jobs.get(job, '')
        build_step = _step_named(_steps(build), '      - name: Verify (${{ matrix.build_type }})')
        if (_step_values(build_step, 'run') != [BUILD_VERIFY_RUN]
                or _step_values(build_step, 'if') != [AUTHZ_SUCCESS]
                or _counted_text(build).count('scripts/ci_verify.py') != 0
                or _counted_text(build).count('ctest --test-dir') != 1):
            findings.append(f'{job} must run the fast Release smoke only on PRs and full profiles otherwise')
        if ('actions/cache' in build
                or re.search(r'(?m)^\s*cache\s*:', build)):
            findings.append(f'{job} must build cold without an Actions cache')
        pytest_step = _step_named(_steps(build), '      - name: Install the CTest pytest runner')
        if pytest_step:
            findings.append(f'{job} must install pytest only for the full profiles')
    for job, body in jobs.items():
        if any(flag in body for flag in ('--exclude-label', '--include-label', '--class-tier')):
            findings.append(f'{job} must keep its full population')
    if not pr:
        body = jobs.get('corpus-parity-subset', '')
        if (_job_values(body, 'uses') != ['./.github/workflows/corpus-parity.yml']
                or _job_block(body, 'with') != ['    with:', '      mode: subset']):
            findings.append('corpus-parity-subset must call corpus-parity.yml with mode subset')
    return findings


def read_ci_text(path: Path, findings: list[str], root: Path | None = None) -> str:
    """A tracked CI file's text, every line break byte exactly as stored.

    Path.read_text() decodes in universal-newline mode: a bare CR reached every
    checker as LF, so the action-pin lint's refusal of it could never fire on a
    real file. This reads the bytes and decodes them as strict UTF-8, never the
    locale's codec. A file that is not UTF-8 is a finding (never a crash) and its
    text, bad bytes replaced, still goes on so the other findings print too. The
    finding names the file relative to root (the repository when None).
    """
    data = path.read_bytes()
    try:
        return data.decode('utf-8')
    except UnicodeDecodeError as error:
        name = path.relative_to(ROOT if root is None else root).as_posix()
        line = data.count(b'\n', 0, error.start) + 1
        findings.append(f'{name}:{line}: not valid UTF-8 ({error.reason} at byte offset '
                        f'{error.start}): save the file as UTF-8')
        return data.decode('utf-8', 'replace')


def _universal_newlines(text: str) -> str:
    """The text as Path.read_text() always gave it: CRLF and a bare CR are LF.

    Every check except the action-pin lint reads this view, so a CRLF file is
    judged exactly as it was before the loaders kept the bytes.
    """
    return text.replace('\r\n', '\n').replace('\r', '\n')


def slow_row_findings(cmake: str) -> list[str]:
    """Check the complete ordered list and its single label assignment."""
    blocks = re.findall(r'^set\(PINEFORGE_PR_SLOW_TESTS\n(.*?)^\)', cmake,
                        re.MULTILINE | re.DOTALL)
    names = re.findall(r'^    (test_[A-Za-z0-9_]+)$', blocks[0], re.MULTILINE) if len(blocks) == 1 else []
    # expectation corrected: 83 -> 105, because Release owns 22 more script rows.
    # expectation corrected: 105 -> 104, because the row that compared two forms of the order core went.
    # expectation corrected: 104 -> 103, because the schema check of the log of admitted orders went with that log.
    # expectation corrected: 103 -> 95, because the eight rows of a reader without a caller went with it.
    if (len(blocks) != 1 or len(names) != 95 or len(set(names)) != 95
            or tuple(names) != PR_SLOW_ROWS
            or cmake.count('APPEND PROPERTY LABELS slow') != 1
            or 'set_property(TEST ${_pf_slow_test} APPEND PROPERTY LABELS slow)' not in cmake
            or 'if(PINEFORGE_BUILD_SOURCE_LAYER AND NOT TEST ${_pf_slow_test})' not in cmake):
        return ['measured slow rows must keep one pinned CMake label list']
    return []


def _cmake_values(args: list[str], variables: dict[str, list[str]]) -> list[str]:
    """Keep unknown references visible until we know whether a label needs them."""
    def replace(match: re.Match) -> str:
        return ';'.join(variables.get(match[1], [match[0]]))

    values = []
    for arg in args:
        value = re.sub(r'\$\{(\w+)\}', replace, arg)
        if '$' in value:
            values.append(value)
        elif value:
            values.extend(_expand_args([value], variables))
    return values


def _foreach_values(args: list[str], variables: dict[str, list[str]]) -> list[str]:
    if args[:1] == ['RANGE']:
        bounds = _cmake_values(args[1:], variables)
        if not 1 <= len(bounds) <= 3 or not all(n.isdecimal() for n in bounds):
            return ['${RANGE ' + ' '.join(bounds) + '}']
        if len(bounds) == 1:
            bounds.insert(0, '0')
        start, stop = map(int, bounds[:2])
        step = int(bounds[2]) if len(bounds) == 3 else 1
        return [str(n) for n in range(start, stop + 1, step)]
    if args[:1] == ['IN']:
        args = args[1:]
        if args[:1] == ['LISTS']:
            end = args.index('ITEMS') if 'ITEMS' in args else len(args)
            return _cmake_values(['${' + name + '}' for name in args[1:end]]
                                 + args[end + 1:], variables)
        if args[:1] == ['ITEMS']:
            args = args[1:]
    return _cmake_values(args, variables)


def _slow_label_names(command: str, args: list[str], variables: dict[str, list[str]],
                      location: str) -> list[str]:
    if command == 'set_tests_properties' and 'PROPERTIES' in args:
        split = args.index('PROPERTIES')
        names = args[:split]
        labels = [args[i + 1] for i in range(split + 1, len(args) - 1, 2)
                  if args[i] == 'LABELS']
    elif command == 'set_property' and args[:1] == ['TEST'] and 'PROPERTY' in args:
        split = args.index('PROPERTY')
        if args[split + 1:split + 2] != ['LABELS']:
            return []
        names = args[1:split]
        if names and names[-1] in ('APPEND', 'APPEND_STRING'):
            names.pop()
        labels = args[split + 2:]
    else:
        return []

    values = _cmake_values(labels, variables)
    if any('$' in value for value in values):
        raise NotCompared(f'{location}: cannot resolve LABELS {values}')
    if 'slow' not in values:
        return []
    rows = _cmake_values(names, variables)
    if not rows or any('$' in row for row in rows):
        raise NotCompared(f'{location}: cannot resolve slow row names {names} to {rows}')
    return rows


def _loop_condition(args: list[str], loops: dict[str, str]) -> bool | None:
    """Resolve conditions on loop values; a build option can go either way."""
    if len(args) == 3 and args[0] in loops:
        value = loops[args[0]]
        if '$' not in value and '${' not in args[2]:  # a pattern can end in $
            if args[1] == 'STREQUAL':
                return value == args[2]
            if args[1] == 'MATCHES':
                return re.search(args[2], value) is not None
    if len(args) == 1 and args[0].upper() in ('FALSE', 'OFF', '0'):
        return False
    return None


def _collect_slow_rows(text: str, path: str, variables: dict[str, list[str]],
                       rows: dict[str, str]) -> None:
    lines: list[int] = []
    commands = parse_cmake_commands(text, path, lines=lines)
    # Index the ends of loop bodies and conditional arms once, even for nested loops.
    stack = []
    ends = {}
    for i, (cmd, _) in enumerate(commands):
        if cmd in ('elseif', 'else', 'endif', 'endforeach'):
            if not stack or (commands[stack[-1]][0] == 'foreach') != (cmd == 'endforeach'):
                raise NotCompared(f'{path}:{lines[i]}: unexpected {cmd}')
            ends[stack.pop()] = i
        if cmd in ('if', 'elseif', 'else', 'foreach'):
            stack.append(i)
    if stack:
        raise NotCompared(f'{path}:{lines[stack[-1]]}: unclosed CMake block')

    def visit(i: int, stop: int, values: dict[str, list[str]], loops: dict[str, str]) -> None:
        while i < stop:
            cmd, args = commands[i]
            location = f'{path}:{lines[i]}'
            if cmd == 'foreach':
                name = args[0]
                saved = values.get(name)
                for item in _foreach_values(args[1:], values):
                    values[name] = [item]
                    visit(i + 1, ends[i], values, {**loops, name: item})
                if saved is None:
                    values.pop(name, None)
                else:
                    values[name] = saved
                i = ends[i]
            elif cmd == 'if':
                branches = []
                taken = False
                while commands[i][0] != 'endif':
                    arm, condition = commands[i]
                    active = True if arm == 'else' else _loop_condition(condition, loops)
                    if not taken and active is not False:
                        branch = values.copy()
                        visit(i + 1, ends[i], branch, loops)
                        branches.append(branch)
                        taken = active is True
                    i = ends[i]
                # A conditional removal must not erase rows from other profiles.
                if not taken:
                    branches.append(values)
                changed = {key for branch in branches for key, value in branch.items()
                           if value is not values.get(key)}
                for key in changed:
                    values[key] = list(dict.fromkeys(
                        item for branch in branches for item in branch.get(key, [])))
            elif cmd == 'set' and args:
                values[args[0]] = _cmake_values(args[1:], values)
            elif cmd == 'list' and len(args) >= 2:
                action, name = args[:2]
                old = values.get(name, [])
                items = _cmake_values(args[2:], values)
                if action in ('APPEND', 'PREPEND'):
                    values[name] = old + items if action == 'APPEND' else items + old
                elif action == 'REMOVE_ITEM':
                    values[name] = [v for v in old if v not in items]
            elif 'LABELS' in args:
                for row in _slow_label_names(cmd, args, values, location):
                    rows.setdefault(row, location)
            i += 1

    visit(0, len(commands), variables, {})


def pinned_slow_row_findings(root: Path, cmake: str,
                             pinned: frozenset[str] = PINNED_SLOW_TEST_ROWS) -> list[str]:
    """Compare the union of slow labels across builds with the verifier's explicit pins."""
    rows: dict[str, str] = {}
    variables: dict[str, list[str]] = {}
    try:
        _collect_slow_rows(_universal_newlines(cmake), 'tests/CMakeLists.txt', variables, rows)
        lanes = sorted(root.glob('tests/lanes.d/*.cmake'))
        if not lanes:
            raise NotCompared('tests/lanes.d: expected registration files, found none')
        for path in lanes:
            _collect_slow_rows(path.read_text(encoding='utf-8'), path.relative_to(root).as_posix(),
                               variables, rows)
        runner = 'runner/CMakeLists.txt'
        _collect_slow_rows((root / runner).read_text(encoding='utf-8'), runner, {}, rows)
    except (NotCompared, OSError, ValueError, re.error) as error:
        return [f'slow rows NOT COMPARED: {error}']
    return [
        f'slow row not pinned: {name} ({rows[name]}): add it to PINNED_SLOW_TEST_ROWS'
        for name in sorted(rows.keys() - pinned)
    ] + [
        f"pinned slow row that CMake doesn't label: {name}"
        for name in sorted(pinned - rows.keys())
    ]


def ci_workflow_findings(ci: str, native: str, promote: str, cmake: str,
                         parity: str, docs: str, post: str, docs_post: str,
                         others: dict[str, str] | None = None,
                         *, curl_action: str | None = None,
                         actions: dict[str, str] | None = None) -> list[str]:
    """Check actual PR/post files together, including every reusable call edge.

    The texts are the files as stored (read_ci_text): the action-pin lint judges
    them so, and every other check gets the universal-newline view it always had.

    Findings retain check order and the first occurrence of each message.
    The YAML/action-pin pass follows the workflow mapping's insertion order
    (ci-post.yml before docs.yml). Supplied actions follow; curl_action is
    appended only when provided and not already present.
    """
    workflows = {'ci.yml': ci, 'ci-post.yml': post, 'native-live.yml': native,
                 'corpus-parity.yml': parity,
                 'docs.yml': docs, 'docs-post.yml': docs_post,
                 'promote-baseline.yml': promote, **(others or {})}
    action_sources = {f'.github/workflows/{name}': text for name, text in workflows.items()}
    action_sources.update(actions or {})
    if curl_action is not None:
        action_sources.setdefault('.github/actions/setup-live-curl/action.yml', curl_action)
    workflows = {name: _universal_newlines(text) for name, text in workflows.items()}
    ci, native, promote, cmake, parity, docs, post, docs_post = map(
        _universal_newlines, (ci, native, promote, cmake, parity, docs, post, docs_post))
    curl_action = None if curl_action is None else _universal_newlines(curl_action)
    findings = runner_findings(workflows)
    if (_release_split_requested(_jobs(workflows.get('release.yml', '')))
            and 'prebuilt-hosted-diagnostic.yml' not in workflows):
        findings.append('release.yml Option C requires its read-only hosted PR diagnostic')
    findings += action_pin_findings(action_sources)
    findings += app_token_environment_findings(workflows)
    if 'gke-pr.yml' in workflows:
        findings += admit_yaml_findings({'.github/workflows/gke-pr.yml': workflows['gke-pr.yml']})
        findings += gke_admit_workflow_findings(workflows['gke-pr.yml'])
    findings += trusted_cache_findings(workflows)
    findings += ci_authz_only_findings(ci)
    findings += pipeline_workflow_findings(post, 'ci-post.yml', pr=False)
    findings += native_workflow_findings(native, curl_action)
    findings += corpus_parity_trigger_findings(parity)
    for name, workflow in (('corpus-parity.yml', parity), ('docs.yml', docs),
                           ('docs-post.yml', docs_post)):
        findings += gated_workflow_findings(workflow, name)
    findings += docs_workflow_findings(docs, docs_post)
    if 'release.yml' in workflows:
        findings += release_bump_workflow_findings(workflows['release.yml'])
        findings += release_rulesets_probe_workflow_findings(
            workflows.get('release-ruleset-probe.yml', ''), workflows['release.yml'])
    for name, workflow in workflows.items():
        if name in RELEASE_JOB_RUNNERS:
            continue
        for job, body in _jobs(workflow).items():
            if any(_CONTINUE_ON_ERROR.match(line) for line in _code(body)):
                findings.append(f'{name} job {job} must not continue on error')
    # Main's copy resolves one merged PR on push or verifies the dispatch
    # inputs against GitHub before admitting promotion. PR objects are fetched
    # only for tree comparison. Both events read the latest required verdicts.
    promote_job = _jobs(promote).get('promote', '')
    guard_job = _jobs(promote).get('promote-guard', '')
    guard_steps = _steps(guard_job)
    promote_steps = _steps(promote_job)
    resolved = _step_named(guard_steps, '        id: pr')
    authorized = _step_named(guard_steps, '        id: authorize')
    exacttree = _step_named(promote_steps, '        id: exacttree')
    head_gate = _step_named(promote_steps, '        id: ci')
    # The lock sits on the promote job alone, exactly this group and never
    # cancelling a run in progress. A workflow-level lock would queue a run
    # before its guard has validated it, so any such lock is refused, and so is
    # any lock on promote-guard.
    if (_job_values(promote_job, 'concurrency') != [
            'group: promote-baseline cancel-in-progress: false']
            or _job_values(promote, 'concurrency')
            or _job_values(guard_job, 'concurrency')):
        findings.append('baseline promotion must queue in group promote-baseline without cancellation')
    resolver_env = (
        'GH_TOKEN: ${{ github.token }}',
        'EVENT_NAME: ${{ github.event_name }}',
        'REPO: ${{ github.repository }}',
        'REF: ${{ github.ref }}',
        'SHA: ${{ github.sha }}',
        'INPUT_MERGE_SHA: ${{ github.event.inputs.merge_commit }}',
        'INPUT_HEAD_SHA: ${{ github.event.inputs.head_sha }}',
        'INPUT_PR_NUMBER: ${{ github.event.inputs.pr_number }}',
        'INPUT_PR_URL: ${{ github.event.inputs.pr_url }}',
        'INPUT_MERGED_AT: ${{ github.event.inputs.merged_at }}',
    )
    resolver_selection = (
        'python3 - 3<<<"$pulls" <<\'PY\'',
        'sha = os.environ["SHA"]',
        'pages = json.loads(open(3, encoding="utf-8").read(), parse_constant=reject_constant)',
        ('matches = [pr for page in pages for pr in page '
         'if pr.get("state") == "closed" '
         'and pr.get("merged_at") is not None '
         'and pr.get("merge_commit_sha") == sha '
         'and isinstance(pr.get("base"), dict) '
         'and pr["base"].get("ref") == "main"]'),
        'if len(matches) != 1:',
    )
    resolver_code = ' '.join(line.strip() for line in _code(resolved))
    # The step makes three paged reads, and each is required by its own call
    # text: one paged read cannot stand in for another.
    resolver_paged_reads = (
        # A dispatch: the pull requests its merge commit lists.
        'gh api --paginate --slurp \\ "repos/$REPO/commits/$INPUT_MERGE_SHA/pulls?per_page=100"',
        # A push: the PR-association lookup of the pushed SHA.
        'gh api --paginate --slurp \\ "repos/$REPO/commits/$SHA/pulls?per_page=100"',
        # A release commit: the pushed commit's own answer, its file list paged.
        'gh api --paginate --slurp "repos/$REPO/commits/$SHA?per_page=100"',
    )
    if (not resolved or _step_values(resolved, 'if')
            or any(value not in resolved for value in resolver_env)
            or any(value not in resolver_code for value in resolver_selection)
            or any(value not in resolver_code for value in resolver_paged_reads)
            or 'repos/$REPO/commits/$SHA/pulls?per_page=100' not in resolved
            or 'github.event.pull_request' in promote
            or 'pull_request_target' in promote):
        findings.append('baseline promotion must resolve the pushed SHA or dispatch inputs without a PR payload')
    # The guard resolves and authorizes before the promote job is admitted.
    # Its main checkout, tree and gate checks precede any release credentials.
    # No extra step before them may acquire credentials or bypass a refusal.
    if ([_step_values(step, 'id') for step in guard_steps] != [['pr'], ['authorize']]
            or _step_values(authorized, 'if') != ["steps.pr.outputs.ok == 'true'"]
            or [_step_values(step, 'id') for step in promote_steps[:4]]
            != [['axis'], [], ['exacttree'], ['ci']]
            or _job_values(promote_job, 'if') != [PROMOTE_IF]
            or len(promote_steps) < 4
            or not any(value.startswith('actions/checkout@')
                       for value in _step_values(promote_steps[1], 'uses'))
            or _step_values(promote_steps[1], 'with') != ['fetch-depth: 0']
            or _step_values(exacttree, 'if')
            or _step_values(head_gate, 'if') != ["steps.exacttree.outputs.ok == 'true'"]
            or any(_step_values(step, 'if') != ["steps.ci.outputs.green == 'true'"]
                   for step in promote_steps[4:])):
        findings.append('baseline promotion must guard resolution, tree and gate checks before credentials')
    engine_gate, _, codegen_gate = head_gate.partition('\n          else\n')
    head_predicates = re.findall(r'^[ \t]*\|[ \t]*(.*?)\s*\' <<< "\$statuses"',
                                 engine_gate, re.MULTILINE | re.DOTALL)
    for index, predicate in enumerate(head_predicates):
        predicate = predicate.strip()
        # Allow wrapping around the entire required conjunction.
        while predicate.startswith('(') and predicate.endswith(')'):
            predicate = predicate[1:-1].strip()
        head_predicates[index] = ' '.join(predicate.split())
    required_head = '.["pineforge/verify"] == "success" and .["pineforge/parity"] == "success"'
    status_pages = '/commits/$HEAD_SHA/statuses?per_page=100'
    if (_events(promote) != {'push', 'workflow_dispatch'}
            or re.search(r'^  pull_request(?:_target)?:', promote, re.MULTILINE)
            or '  statuses: read' not in promote
            or '  pull-requests: read' not in promote
            or '  id-token: write' not in promote
            or promote.count('needs.promote-guard.outputs.head_sha') != 3
            or promote.count('needs.promote-guard.outputs.pr_number') != 2
            or promote.count('refs/pull/') != 1
            or status_pages not in engine_gate or status_pages not in codegen_gate
            or '/commits/$HEAD_SHA/check-runs?per_page=100' not in codegen_gate
            or 'gh api --paginate' not in engine_gate or codegen_gate.count('gh api --paginate') != 2
            or 'reduce (.[][]) as $s' not in engine_gate
            or 'if has($s.context) then . else .[$s.context] = $s.state end' not in engine_gate
            or head_predicates != [required_head]
            or head_gate.count('echo "green=false" >> "$GITHUB_OUTPUT"; exit 0') != 3):
        findings.append("baseline promotion must run main's copy and require "
                        "the latest head verify and parity statuses")
    # The job pin cannot see inherited workflow settings.
    for key in ('defaults', 'env'):
        if _job_values(promote, key):
            findings.append(f'baseline promotion must not define workflow-level {key}')
    promotion_jobs = _jobs(promote)
    if _job_values(promotion_jobs.get('promote-guard', ''), 'defaults'):
        findings.append('baseline promotion promote-guard must not define job-level defaults')
    promotion_text = _jobs_text(promote) or ''
    promotion_headers = list(_JOB_HEADER.finditer(promotion_text))
    # The guard's grants are exactly these two reads, in this order: the
    # block's lines fold onto one value, so any other scope, a write level or
    # a missing grant differs.
    if ([header.group(1) for header in promotion_headers] != ['promote-guard', 'promote']
            or _job_values(guard_job, 'permissions') != ['contents: read pull-requests: read']
            or promotion_text[promotion_headers[0].start():promotion_headers[1].start()]
            != PROMOTE_GUARD):
        findings.append('baseline promotion must start with the pinned read-only promote-guard')
    promotion = promotion_jobs.get('promote', '')
    if (_job_values(promotion, 'needs') != ['[promote-guard]']
            or _job_values(promotion, 'if') != [PROMOTE_IF]):
        findings.append('baseline promotion must need promote-guard and require successful authorization')
    # PRs are squash-merged, so the PR head is never an ancestor of the base
    # branch. The merge commit (the resolved merge_commit_sha, or the dispatch
    # input) must be on the base branch and carry the gated PR head's tree; the
    # campaign tool gets that tree and promotes only the pair the merge gate's
    # verdict measured for it. Every skip exits green before promotion.
    merge_env = 'MERGE_SHA: ${{ needs.promote-guard.outputs.merge_sha }}'
    head_env = 'HEAD_SHA: ${{ needs.promote-guard.outputs.head_sha }}'
    if (promote.count(merge_env) != 2 or promote.count(head_env) != 3
            or promote.count('PR_NUMBER: ${{ needs.promote-guard.outputs.pr_number }}') != 2
            or 'PR_URL: ${{ needs.promote-guard.outputs.pr_url }}' not in promote
            or 'MERGED_AT: ${{ needs.promote-guard.outputs.merged_at }}' not in promote
            or '      head_sha:\n' not in promote
            or 'BASE_REF: main' not in exacttree
            or 'git fetch --quiet origin "$BASE_REF" "+refs/pull/$PR_NUMBER/head:refs/remotes/origin/pr-head"'
            not in exacttree
            or 'git merge-base --is-ancestor "$MERGE_SHA" "refs/remotes/origin/$BASE_REF"' not in exacttree
            or '--is-ancestor "$HEAD_SHA"' in promote
            or 'merge_tree=$(git rev-parse "$MERGE_SHA^{tree}")' not in exacttree
            or 'head_tree=$(git rev-parse "$HEAD_SHA^{tree}")' not in exacttree
            or 'if [ "$merge_tree" != "$head_tree" ]; then' not in exacttree
            or exacttree.count('echo "ok=false" >> "$GITHUB_OUTPUT"; exit 0') != 2
            or 'MERGE_TREE: ${{ steps.exacttree.outputs.merge_tree }}' not in promote
            or '--merge-commit "$MERGE_SHA" --head-sha "$HEAD_SHA" --merge-tree "$MERGE_TREE"'
            not in promote
            or '--ci-head "$HEAD_SHA" --ci-green' not in promote
            or 'if [ "$code" = "2" ]; then' not in promote):
        findings.append('baseline promotion must admit a squash merge by tree equality only')
    findings += slow_row_findings(cmake)
    try:
        rows = fast_rows(cmake)
    except ValueError:
        rows = []
    if (hashlib.sha256(('\n'.join(rows) + '\n').encode()).hexdigest() != PR_FAST_ROWS_SHA256
            or cmake.count('APPEND PROPERTY LABELS fast') != 1
            or '\n'.join(_code(cmake)).count('\n'.join(_code(FAST_TEST_REGISTRATION))) != 1
            or _code(cmake)[-len(_code(FAST_TEST_REGISTRATION)):] != _code(FAST_TEST_REGISTRATION)):
        findings.append('PR fast rows must keep one pinned CMake label list and executable build target')
    return list(dict.fromkeys(findings))


# Cloudflare's production branch is called main; the engine's own main must never reach it.
DOCS_DEPLOY_BRANCH = ("DEPLOY_BRANCH: ${{ github.ref_name == 'docs-live' && 'main' || "
                      "format('preview-{0}', github.ref_name) }}")


def docs_workflow_findings(workflow: str, post: str | None = None) -> list[str]:
    """PR docs only build; the separate docs-live/dispatch workflow also deploys, and only docs-live to the site."""
    findings = []
    events = workflow.split('\non:\n', 1)
    events = events[1].split('\npermissions:', 1)[0] if len(events) == 2 else ''
    pr = re.search(r'^  pull_request:[^\n]*(?:\n(?:    [^\n]*|[ \t]*))*', events, re.MULTILINE)
    if not pr:
        findings.append('docs.yml must build on pull_request')
    elif _code(pr[0]) != _code(DOCS_PR_TRIGGER):
        findings.append('docs.yml must exclude only .github-only PRs from documentation builds')
    if _events(workflow) != {'pull_request'}:
        findings.append('docs.yml must retain only pull_request')
    if ('cloudflare/wrangler-action@' in workflow
            or 'secrets.' in '\n'.join(_code(_jobs(workflow).get('build', '')))):
        findings.append('docs.yml must contain no deployment step or deployment secrets')
    for name, text in (('docs.yml', workflow), *([] if post is None else [('docs-post.yml', post)])):
        jobs = _jobs(text)
        if set(jobs) != {'authz', 'build'} or _needs(jobs.get('build', '')) != ['authz']:
            findings.append(f'{name} must retain authz and its dependent build job')
        build = _step_named(_steps(jobs.get('build', '')), '      - name: Build site')
        if _step_values(build, 'run') != ['| set -euo pipefail bash docs/build.sh --self-test-seo bash docs/build.sh']:
            findings.append(f'{name} must build documentation after its SEO self-test')
    if post is not None:
        expected = 'on:\n  push:\n    branches: [docs-live]\n  workflow_dispatch: {}\n'
        if _job_block(post, 'on') != _code(expected):
            findings.append('docs-post.yml must retain only docs-live pushes and manual dispatch')
        if [line.strip() for line in post.splitlines() if 'DEPLOY_BRANCH:' in line] != [DOCS_DEPLOY_BRANCH]:
            findings.append('docs-post.yml must deploy docs-live alone to the site and every other branch as a preview')
        deploy = _step_named(_steps(_jobs(post).get('build', '')),
                             '      - name: Deploy to Cloudflare Pages')
        if (_step_values(deploy, 'uses') != ['cloudflare/wrangler-action@9acf94ace14e7dc412b076f2c5c20b8ce93c79cd']
                or _step_values(deploy, 'if')
                or 'apiToken: ${{ secrets.CLOUDFLARE_API_TOKEN }}' not in deploy
                or 'accountId: ${{ secrets.CLOUDFLARE_ACCOUNT_ID }}' not in deploy
                or 'pages deploy docs/site/html' not in deploy):
            findings.append('docs-post.yml must retain its Cloudflare deployment on every successful build')
    return findings


def docs_workflow_self_test(workflow: str, post: str) -> int:
    if docs_workflow_findings(workflow, post):
        print('docs workflow contract: current workflow fails')
        return 1
    no_pr = workflow.replace(DOCS_PR_TRIGGER, '', 1)
    deploy_on_pr = workflow.replace('      - name: Upload artifact\n',
        '      - uses: cloudflare/wrangler-action@9acf94ace14e7dc412b076f2c5c20b8ce93c79cd # v3.15.0\n      - name: Upload artifact\n', 1)
    no_deploy = post.replace('uses: cloudflare/wrangler-action@9acf94ace14e7dc412b076f2c5c20b8ce93c79cd # v3.15.0', 'run: "true"', 1)
    from_main = post.replace('    branches: [docs-live]\n', '    branches: [main]\n', 1)
    main_to_site = post.replace(DOCS_DEPLOY_BRANCH, 'DEPLOY_BRANCH: ${{ github.ref_name }}', 1)
    if (no_pr == workflow or deploy_on_pr == workflow
            or post in (no_deploy, from_main, main_to_site)):
        print('docs workflow contract: could not form all five mutations')
        return 1
    if (not docs_workflow_findings(no_pr, post)
            or not docs_workflow_findings(deploy_on_pr, post)
            or not docs_workflow_findings(workflow, no_deploy)
            or not docs_workflow_findings(workflow, from_main)
            or not docs_workflow_findings(workflow, main_to_site)):
        print('docs workflow contract: a mutation escaped')
        return 1
    print('docs workflow contract: missing PR trigger, PR deploy, missing post deploy, and main on the site refused')
    return 0


_LITERAL_RUNNER_LABEL = r'''(?:"[^"\n]+"|'[^'\n]+'|[A-Za-z0-9_.-]+)'''


def ci_authz_only_findings(workflow: str) -> list[str]:
    """The retained PR workflow has one hosted authorization context."""
    findings = []
    if _events(workflow) != {'pull_request'}:
        findings.append('ci.yml must retain only the pull_request trigger')
    if _job_block(workflow, 'on') != _code(CI_EVENTS):
        findings.append('ci.yml must keep its exact unfiltered PR triggers')
        findings.append('ci.yml must run on every pull_request without event filters')
    if _job_block(workflow, 'concurrency') != _code(CI_CONCURRENCY):
        findings.append('ci.yml must retain its PR concurrency group and cancellation')
    if _job_values(workflow, 'permissions') != ['contents: read']:
        findings.append('ci.yml must retain contents: read workflow permissions')
    jobs = _jobs(workflow)
    if set(jobs) != {'authz'}:
        findings.append('ci.yml must retain only its authz job after PR legs move to gke-pr')
    authz = jobs.get('authz', '')
    # The probe's authz job and ci.yml's copy both run on the hosted image, so the
    # canon is the probe's authz job as pinned (the runner line is pinned just below).
    canon = _jobs(RELEASE_RULESETS_PROBE_WORKFLOW)['authz']
    if (_unparsed(workflow) or _code(authz) != _code(canon)):
        findings.append('ci.yml must start with the verbatim canon authz job')
    if (_job_values(authz, 'runs-on') != ['ubuntu-24.04']
            or _job_values(authz, 'permissions') != ['{}']
            or not _steps(authz)):
        findings.append('ci.yml authz must remain a hosted read-only authorization gate')
    if 'actions/cache' in workflow or re.search(r'(?m)^\s*cache\s*:', workflow):
        findings.append('ci.yml must not retain an Actions cache')
    return findings


def actionlint_runner_label_findings(source: Path) -> list[str]:
    """Check the repo's simple block-list config without a YAML dependency.

    Unsupported config shapes fail closed; actionlint in workflow-lint also
    parses this same required file with its full YAML/schema parser.
    """
    config_name = '.github/actionlint.yaml'
    findings = []
    try:
        config = _universal_newlines(read_ci_text(source / config_name, findings, source))
    except OSError as error:
        return [f'{config_name}: cannot read config: {error}']
    lines = [re.sub(r'\s+#.*$', '', line).rstrip() for line in _code(config)]
    entries = [re.fullmatch(r'    - (' + _LITERAL_RUNNER_LABEL + r')', line)
               for line in lines[2:]]
    empty_hosted = lines == ['self-hosted-runner:', '  labels: []']
    if not empty_hosted and (lines[:2] != ['self-hosted-runner:', '  labels:']
                             or not entries or not all(entries)):
        return [*findings,
                f'{config_name}: cannot parse config: expected self-hosted-runner.labels '
                'as a block list of literal labels']
    declared = {entry.group(1).strip('\'"') for entry in entries}
    for path in sorted((source / '.github/workflows').glob('*')):
        if path.suffix not in ('.yml', '.yaml'):
            continue
        workflow = _universal_newlines(read_ci_text(path, findings, source))
        if _unparsed(workflow):
            findings.append(f'{path.name}: cannot parse jobs for literal runner labels')
            continue
        for job, body in _jobs(workflow).items():
            mapping = '\n'.join(_job_block(body, 'runs-on')[1:])
            values = _job_values(mapping, 'labels') if mapping else _job_values(body, 'runs-on')
            resolved, _ = _resolved_runner_values(workflow, body)
            values += [value for value in resolved if value not in values
                       and value.startswith(('pf-', 'gke-', 'gkp-'))]
            if _native_runner_matrix(path.name, job, body):
                values = [row['runner'] for row in _matrix_rows(body)]
            for value in values:
                if not value.startswith('['):
                    if value.startswith(('pf-', 'gke-', 'gkp-')) and re.fullmatch(_LITERAL_RUNNER_LABEL, value):
                        if value not in declared:
                            findings.append(f'{path.name} job {job}: label "{value}" is not declared '
                                            f'in {config_name}')
                    continue
                if not re.fullmatch(r'\[\s*' + _LITERAL_RUNNER_LABEL
                                    + r'(?:\s*,\s*' + _LITERAL_RUNNER_LABEL
                                    + r')*\s*,?\s*\]', value):
                    findings.append(f'{path.name} job {job}: cannot parse literal runs-on array')
                    continue
                labels = {token.strip('\'"') for token in re.findall(_LITERAL_RUNNER_LABEL, value)
                          if '${{' not in token}
                if mapping or 'self-hosted' in labels:
                    for label in sorted(labels - declared):
                        findings.append(f'{path.name} job {job}: label "{label}" is not declared '
                                        f'in {config_name}')
    return list(dict.fromkeys(findings))


RUN_JSON_TESTS = 'run_json_*_test.py'


class CheckCommand(tuple):
    """A binding (name, argv) tuple with an explicit concurrency opt-in."""

    def __new__(cls, name: str, argv: list[str], *, parallel: bool = False):
        command = super().__new__(cls, (name, argv))
        command.parallel = parallel
        return command


def run_json_harness_command(source: Path) -> list[str]:
    """pytest over the Docker harness modules and the runner's image comparison.
    -rs shows why an image comparison was skipped; -B and no cacheprovider leave the checkout
    clean. A missing pytest is an import error, so the stage fails, never
    skips. With no file found the argv names the pattern itself, which pytest
    refuses (file not found), instead of collecting the whole tree."""
    tests = sorted(str(path) for path in (source / 'docker').glob(RUN_JSON_TESTS))
    if tests:
        tests.append(str(source / 'tests/test_runner_symbol_metadata_image.py'))
    return [sys.executable, '-B', '-m', 'pytest', '-q', '-rs', '-p', 'no:cacheprovider',
            '--rootdir', str(source), *(tests or [str(source / 'docker' / RUN_JSON_TESTS)])]


def check_commands(source: Path, output: Path | None = None,
                   *, env: dict[str, str] | None = None, tier: str = 'all') -> list[tuple]:
    if tier not in ('all', 'fast', 'slow', 'github-only'):
        raise ValueError(f'unknown preflight tier: {tier}')
    output_dir = (source / 'build-ci-preflight') if output is None else output
    workflows = sorted(str(path) for path in (source / '.github/workflows').glob('*')
                       if path.suffix in ('.yml', '.yaml'))
    class_args = (['--class-tier', 'fast']
                  if tier == 'all' and verifier_class_tier(os.environ if env is None else env) == 'fast'
                  else [])
    commands = [
        ('shellcheck-version', ['shellcheck', '--version']),
        ('actionlint-runner-labels',
         [sys.executable, str(source / 'scripts/ci_preflight.py'),
          '--check-actionlint-runner-labels']),
        CheckCommand('runner-allowlist',
                     [sys.executable, str(source / 'scripts/ci_preflight.py'),
                      '--check-runner-allowlist'],
                     parallel=True),
        # Require the config explicitly: absent/malformed config and undeclared
        # literal self-hosted labels are actionlint findings, including in new
        # workflows. A missing workflows directory must not lint another tree.
        ('workflow-lint', ['actionlint', '-color',
                           '-config-file', str(source / '.github/actionlint.yaml'),
                           *(workflows or [str(source / '.github/workflows/*.yml')])]),
        ('ci-workflow-contract', [sys.executable, str(source / 'scripts/ci_preflight.py'),
                                  '--check-ci-workflow']),
        ('docs-workflow-contract', [sys.executable, str(source / 'scripts/ci_preflight.py'),
                                    '--check-docs-workflow']),
        ('docs-workflow-contract-tests',
         [sys.executable, str(source / 'scripts/ci_preflight.py'),
          '--self-test-docs-workflow']),
        *source_guard_commands(source),
        # The two strategy-module stamps: a change that moves a pinned C ABI
        # layout raises PF_ABI_VERSION, and one that moves a layout the live
        # report reader shares, or the measured pins of that layout, raises
        # PF_STREAM_ENGINE_LAYOUT_VERSION. The stage takes no argument: its
        # range is the run's own (the pull request or push event, else the
        # base a build host was given), and a range it cannot establish fails.
        # Fast and full tiers only: a change that reaches the github-only tier
        # touches no source file.
        ('abi-pin-guard',
         [sys.executable, str(source / 'scripts/check_abi_pin_guard.py')]),
        # Source bounds: a new growable container in the scanned engine, inline
        # header or generated C++ needs a manifest entry whose bound names only
        # declared fixed inputs; the existing sites are listed OPEN, never PASS
        # (ci/cr150-source-bounds.yaml). Unconditional: a merge that adds a site
        # in a file this change never touched fails here as well. A missing
        # manifest, an empty file set or a scan with no sites exits 2 (fails).
        ('source-guard-cr150-source-bounds',
         [sys.executable, str(source / 'scripts/cr150_source_gate.py'),
          '--root', str(source)]),
        # The gate's own mutation controls: each class of unlisted site, bad
        # bound, empty scan and missing manifest must change the verdict.
        # These opt-ins read the checkout; mutations use private temporary
        # copies. No stage in this group consumes another stage's output.
        CheckCommand('cr150-source-gate-tests',
                     [sys.executable, str(source / 'scripts/test_cr150_source_gate.py')],
                     parallel=True),
        # Random draw ordering: two random draws whose
        # order C++ leaves to the compiler build a different battery on x86-64
        # GCC than on AppleClang -- the same portability defect at ten sites.
        CheckCommand('rng-draw-order-tests',
                     [sys.executable, str(source / 'scripts/test_check_rng_draw_order.py')],
                     parallel=True),
        CheckCommand('rng-draw-order',
                     [sys.executable, str(source / 'scripts/check_rng_draw_order.py')],
                     parallel=True),
        ('verifier-tests',
         [sys.executable, str(source / 'scripts/ci_run_unittest_shards.py'),
          str(source / 'scripts/test_ci_verify.py'),
          '--log-dir', str(output_dir / 'verifier-tests-shards'), *class_args]),
        CheckCommand('preflight-tests',
                     [sys.executable, str(source / 'scripts/ci_run_unittest_shards.py'),
                      str(source / 'scripts/test_ci_preflight.py'),
                      '--shards', str(min(8, default_shard_count())),
                      '--log-dir', str(output_dir / 'preflight-tests-shards')],
                     parallel=True),
        ('unittest-shards-tests',
         [sys.executable, str(source / 'scripts/ci_test_run_unittest_shards.py')]),
        ('verifier-paths-tests',
         [sys.executable, str(source / 'scripts/test_ci_verifier_paths.py')]),
        CheckCommand('native-c-surface-tests',
                     [sys.executable, str(source / 'scripts/test_check_native_c_api_surface.py')],
                     parallel=True),
        ('native-x86-release-tests',
         [sys.executable, str(source / 'scripts/test_ci_native_x86_release.py')]),
        ('kernel-residuals-tests',
         [sys.executable, str(source / 'scripts/test_check_kernel_residuals.py')]),
        ('corpus-parity-identity-tests',
         [sys.executable, str(source / 'scripts/test_corpus_trades_identity.py')]),
        ('macos-parity-tests',
         [sys.executable, str(source / 'scripts/test_macos_parity.py')]),
        ('seeded-risk-experiment-tests',
         [sys.executable, str(source / 'scripts/test_check_seeded_risk_experiment.py')]),
        ('verify-corpus-metrics-tests',
         [sys.executable, str(source / 'scripts/test_verify_corpus_metrics.py')]),
        ('verify-corpus-money-tests',
         [sys.executable, str(source / 'scripts/test_verify_corpus_money.py')]),
        ('verify-corpus-limits-tests',
         [sys.executable, str(source / 'scripts/test_verify_corpus_limits.py')]),
        # Parity subset coverage: the pull-request subset witnesses
        # every mutation of the recorded battery the full sweep caught.
        ('corpus-parity-subset-cover-tests',
         [sys.executable, str(source / 'scripts/test_corpus_parity_subset_cover.py')]),
        ('corpus-sha-validation-tests',
         [sys.executable, str(source / 'scripts/test_validate_corpus_sha.py')]),
        ('corpus-gitlink-result-tests',
         [sys.executable, str(source / 'scripts/test_check_corpus_gitlink_result.py')]),
        ('corpus-file-digest-tests',
         [sys.executable, str(source / 'scripts/test_write_corpus_file_digests.py')]),
        ('corpus-admission-variant-tests',
         [sys.executable, str(source / 'scripts/test_ci_corpus_variant.py')]),
        # The JSON report keys outlive the removed C spellings, and
        # release.yml's version arithmetic is a tested script.
        ('report-schema-key-tests',
         [sys.executable, str(source / 'scripts/test_report_schema_keys.py')]),
        # EN-132: the checker itself comes from source_guard_commands above;
        # its negative controls and independent D4 route need no engine.
        CheckCommand('selected-window-ownership-tests',
                     [sys.executable, '-I', '-B',
                      str(source / 'tests/ownership/test_manifest_checker.py')],
                     parallel=True),
        # Recorded outputs: the keys, order and value rules of run_json's
        # "outputs" block, with no engine (docs/outputs.md).
        ('report-outputs-key-tests',
         [sys.executable, str(source / 'scripts/test_report_outputs_keys.py')]),
        ('run-strategy-trade-reasons-tests',
         [sys.executable, str(source / 'scripts/test_run_strategy_trade_reasons.py')]),
        ('run-strategy-settings-source-tests',
         [sys.executable, str(source / 'scripts/test_run_strategy_settings_source.py')]),
        ('run-strategy-options-tests',
         [sys.executable, str(source / 'scripts/test_run_strategy_options.py')]),
        ('run-strategy-feed-options-tests',
         [sys.executable, str(source / 'scripts/test_run_strategy_feed_options.py')]),
        ('run-strategy-request-calendars-tests',
         [sys.executable, str(source / 'scripts/test_run_strategy_request_calendars.py')]),
        ('release-version-tests',
         [sys.executable, str(source / 'scripts/test_release_version.py')]),
        # Includes the single App-only main pull_request barrier, complete
        # Actions/ruleset pages, permission docs, bump identity/parent/tree diff.
        # Binding in both fast/all.
        CheckCommand('release-gate-tests',
                     [sys.executable, str(source / 'scripts/test_ci_release_gate.py')],
                     parallel=True),
        CheckCommand('rerun-preempted-tests',
                     [sys.executable, str(source / 'scripts/test_ci_rerun_preempted.py')],
                     parallel=True),
        # The transport uses Bash 4 parameter expansion; Darwin's default
        # Bash 3 cannot run it. Linux retains every transport control.
        *([CheckCommand('prebuilt-bookworm-tests',
                       [sys.executable, str(source / 'scripts/test_build_prebuilt_bookworm.py'),
                        '--scratch-root', str(output_dir)],
                       parallel=True)]
          if sys.platform.startswith('linux') else []),
        # All real ELF/archive rows and their mutations require Linux cc,
        # GNU ar/readelf; missing tools fail in setUpClass. Darwin's compiler
        # emits Mach-O. run_checks creates this owned output/scratch root
        # before invoking any stage; keep the complete suite unfiltered.
        *([('prebuilt-glibc-tests',
            [sys.executable, '-B', str(source / 'scripts/test_check_prebuilt_glibc.py'),
             '--scratch-root', str(output_dir), '-v'])]
          if sys.platform.startswith('linux') else []),
        # R5 run-failure codes: the catalog diff release.yml stamps is a tested
        # script, and the code tables of docs/pages/run-failure-codes.md are
        # generated from the catalog it diffs.
        CheckCommand('run-failure-diff-tests',
                     [sys.executable, str(source / 'scripts/test_gen_run_failure_catalog_diff.py')],
                     parallel=True),
        # R5 run-failure codes: docker/run_json.py's failure line, its own codes
        # held to docker/run_failure_codes.json, and the syminfo, symbol-feed
        # and diagnostics harness paths. The tests need pytest: CI installs
        # scripts/requirements-preflight.txt (pytest 9.1.1, the remote
        # verifier's), and without it the stage fails.
        ('run-json-harness-tests', run_json_harness_command(source)),
        # Baseline promotion: the guard's real resolve step, run by bash with a
        # fake gh and a fake sleep, retries an empty pull-request association
        # and skips green only for a release commit. It needs pytest as well,
        # so it is a slow-tier stage beside the harness tests above.
        ('promote-guard-lookup-tests',
         [sys.executable, '-B', '-m', 'pytest', '-q', '-p', 'no:cacheprovider',
          '--rootdir', str(source),
          str(source / 'scripts/test_promote_guard_lookup_retry.py')]),
        # Documentation CI: ci.yml skips its proof jobs on a documentation-only
        # change, and scripts/ci_docs_only.py's rule decides which that is.
        ('docs-only-tests',
         [sys.executable, str(source / 'scripts/test_ci_docs_only.py')]),
        CheckCommand('design-inventory-tests',
                     [sys.executable, str(source / 'scripts/test_check_design_inventory.py')],
                     parallel=True),
        CheckCommand('design-inventory',
                     [sys.executable, str(source / 'scripts/check_design_inventory.py')],
                     parallel=True),
        ('detached-comments-tests',
         [sys.executable, str(source / 'scripts/measure_detached_comments.py'),
          '--self-test']),
        ('detached-comments',
         [sys.executable, str(source / 'scripts/measure_detached_comments.py'),
          '--check-ceiling']),
        ('native-tempdir-tests',
         [sys.executable, str(source / 'scripts/check_native_cpp_versions.py'),
          '--self-test-tempdir']),
        ('dangling-comment-names-tests',
         [sys.executable, str(source / 'scripts/test_check_dangling_comment_names.py')]),
        CheckCommand('doc-anchors-tests',
                     [sys.executable, str(source / 'scripts/test_check_doc_anchors.py')],
                     parallel=True),
        CheckCommand('doc-anchors',
                     [sys.executable, str(source / 'scripts/check_doc_anchors.py')],
                     parallel=True),
        CheckCommand('doc-lint-tests',
                     [sys.executable, str(source / 'scripts/test_check_doc_lint.py')],
                     parallel=True),
        CheckCommand('doc-lint',
                     [sys.executable, str(source / 'scripts/check_doc_lint.py')],
                     parallel=True),
        ('public-role-words-tests', [sys.executable, str(source / 'scripts/test_check_public_role_words.py')]),
        ('public-role-words', [sys.executable, str(source / 'scripts/check_public_role_words.py')]),
        ('public-text-added-tests', [sys.executable, str(source / 'scripts/test_check_public_text_added.py')]),
        ('public-text-added', [sys.executable, str(source / 'scripts/check_public_text_added.py')]),
        # Every kernel `source_*` seam and every kernel member or row field the
        # source layer writes has an ADR-0001 row stating its writer and rule.
        CheckCommand('kernel-seam-rows-tests',
                     [sys.executable, str(source / 'scripts/test_check_kernel_seam_rows.py')],
                     parallel=True),
        CheckCommand('kernel-seam-rows',
                     [sys.executable, str(source / 'scripts/check_kernel_seam_rows.py')],
                     parallel=True),
        # NOT advisory: the migration page's coverage claim is L14-B's own, and
        # it is true on this tree. A `strategy.*` name added to the Pine v6
        # inventory without a row on that page fails here immediately.
        ('doc-pine-coverage',
         [sys.executable, str(source / 'scripts/check_pine_to_native_coverage.py')]),
        ('doc-pine-coverage-tests',
         [sys.executable, str(source / 'scripts/test_check_pine_to_native_coverage.py')]),
        ('duplicate-test-names-tests',
         [sys.executable, str(source / 'scripts/test_check_duplicate_test_names.py')]),
        ('duplicate-test-names',
         [sys.executable, str(source / 'scripts/check_duplicate_test_names.py'),
          '--root', str(source)]),
        # A function that a strategy may leave out is linked only through
        # PF_LINKED: the linker of macOS refuses a weak reference that no file
        # defines, and the Linux builds do not show it.
        CheckCommand('weak-strategy-names-tests',
                     [sys.executable, str(source / 'scripts/test_check_weak_strategy_names.py')],
                     parallel=True),
        CheckCommand('weak-strategy-names',
                     [sys.executable, str(source / 'scripts/check_weak_strategy_names.py')],
                     parallel=True),
        # A test that includes the Pine layer and is registered outside
        # if(PINEFORGE_BUILD_SOURCE_LAYER) fails to link in the kernel profile
        # only, and no GitHub job builds that profile.
        CheckCommand('kernel-registrations-tests',
                     [sys.executable, str(source / 'scripts/test_check_kernel_registrations.py')],
                     parallel=True),
        CheckCommand('kernel-registrations',
                     [sys.executable, str(source / 'scripts/check_kernel_registrations.py')],
                     parallel=True),
        # The settings of a run tell the time zone and the hours of its market.
        # A rule that knows one market gives every other one other answers.
        CheckCommand('market-names-tests',
                     [sys.executable, str(source / 'scripts/test_check_market_names.py')],
                     parallel=True),
        CheckCommand('market-names',
                     [sys.executable, str(source / 'scripts/check_market_names.py')],
                     parallel=True),
    ]
    if tier == 'github-only':
        return [entry for entry in commands if entry[0] in GITHUB_ONLY_PREFLIGHT_STAGES]
    return [entry for entry in commands
            if tier == 'all' or (entry[0] in SLOW_PREFLIGHT_STAGES) == (tier == 'slow')]


def _utc_now() -> str:
    return datetime.now(timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')


_NOT_COMPARED_LINE = re.compile(r'^(?:[^\s:][^:\n]*:\s+)?NOT COMPARED:\s*(\S.*)$')


def _not_compared_reason(*streams: bytes) -> str | None:
    """Return the reason from a guard's NOT COMPARED line, or None if absent."""
    for stream in streams:
        for line in stream.decode('utf-8', 'replace').splitlines():
            match = _NOT_COMPARED_LINE.match(line)
            if match:
                return match.group(1).strip()
    return None


def run_checks(commands: list[tuple], output: Path, *, source: Path = ROOT) -> int:
    """Run every stage, log it, and return 0 if a nonempty plan has no failed stage.

    A stage may be ``(name, argv)`` or ``(name, argv, advisory)``. An advisory
    stage still runs and prints its findings, recording ordinary failures as
    ``reported``. An invalid skip fails even an advisory stage. Only commands explicitly
    marked ``parallel=True`` join the independent group, after all serial
    stages finish. Plain tuples stay serial and never overlap that group.
    Summary rows retain declaration order, including during the run.
    """
    output.mkdir(parents=True, exist_ok=True)
    run_t0 = time.monotonic()
    summary = {'schemaVersion': 'pineforge-ci-preflight/v1', 'status': 'incomplete',
               'scope': 'workflow and source checks only; full verification still required',
               'startedAt': _utc_now(), 'stages': []}
    summary_path = output / 'preflight-summary.json'
    stages: dict[int, dict] = {}
    record_lock = threading.Lock()

    def record() -> None:
        summary['stages'] = [stages[index] for index in sorted(stages)]
        summary_path.write_text(json.dumps(summary, indent=2) + '\n')

    record()

    def run_stage(item: tuple[int, tuple]) -> None:
        index, entry = item
        name, argv = entry[0], entry[1]
        advisory = bool(entry[2]) if len(entry) > 2 else False
        # The stage that judges a range of commits: at main's own tip, outside
        # a pull request or push event, it has nothing to compare.
        history_stage = name == 'abi-pin-guard'
        with record_lock:
            print(f'ci_preflight: {name}: {shlex.join(argv)}'
                  + (' [advisory]' if advisory else ''), flush=True)
            stage_t0 = time.monotonic()
            stage = {'name': name, 'argv': argv, 'status': 'running', 'exitCode': None,
                     'advisory': advisory, 'log': name + '.log',
                     'startedAt': _utc_now(), 'seconds': None}
            stages[index] = stage
            record()
        # Independent Python checks must not race over import caches in the
        # checkout. Preserve their argv and the serial environment contract.
        env = ({**os.environ, 'PYTHONDONTWRITEBYTECODE': '1'}
               if getattr(entry, 'parallel', False) else None)
        try:
            result = subprocess.run(argv, cwd=source, capture_output=True, env=env)
            code, log = result.returncode, result.stdout + result.stderr
            notice = MAIN_TIP_NOTICE.encode()
            main_tip = any(notice in stream.splitlines()
                           for stream in (result.stdout, result.stderr) if notice in stream)
            private_skip = False
            if (code == 77 and name == 'source-guard-native-versions' and not advisory
                    and not main_tip and not private_fixtures_overlay()):
                from check_native_cpp_versions import missing_private_fixtures
                reasons = {(PRIVATE_FIXTURE_SKIP_LITERAL + path.relative_to(source).as_posix()).encode()
                           for path in missing_private_fixtures(source)}
                private_skip = any(not reasons.isdisjoint(stream.splitlines())
                                   for stream in (result.stdout, result.stderr))
            not_compared = (_not_compared_reason(result.stderr, result.stdout)
                            if code == 2 and not advisory and not main_tip else None)
        except OSError as error:
            code, log = 127, str(error).encode()
            main_tip = private_skip = False
            not_compared = None
        seconds = round(time.monotonic() - stage_t0, 3)
        (output / stage['log']).write_bytes(log)
        with record_lock:
            stage['seconds'] = seconds
            if log:
                print(f'ci_preflight: {name}: output ({stage["log"]})', flush=True)
                print(log.decode('utf-8', 'replace'),
                      end='' if log.endswith(b'\n') else '\n', flush=True)
            if private_skip:
                print(f'ci_preflight: {name}: skipped (exit 77, private fixtures absent)',
                      flush=True)
                stage.update(status='skipped', exitCode=code)
            elif main_tip and code == 77 and not advisory and history_stage:
                print(f"ci_preflight: {name}: skipped (exit 77, main's own tip "
                      "has nothing to compare)", flush=True)
                stage.update(status='skipped', exitCode=code)
            elif main_tip or code == 77:
                stage.update(status='failed', exitCode=code)
            elif code and advisory:
                print(f'ci_preflight: {name}: exit {code}, reported only '
                      '(this stage is declared advisory)', flush=True)
                stage.update(status='reported', exitCode=code)
            elif not_compared is not None:
                print(f'ci_preflight: NOT COMPARED {name}: exit {code} ({not_compared}); '
                      f'log: {output / stage["log"]}', flush=True)
                stage.update(status='not_compared', exitCode=code, reason=not_compared)
            else:
                stage.update(status='passed' if code == 0 else 'failed', exitCode=code)
            if stage['status'] == 'failed':
                print(f'ci_preflight: FAIL {name}: exit {code}; '
                      f'log: {output / stage["log"]}', flush=True)
            record()

    parallel = []
    for index, entry in enumerate(commands):
        if getattr(entry, 'parallel', False):
            parallel.append((index, entry))
        else:
            run_stage((index, entry))
    if parallel:
        with ThreadPoolExecutor(max_workers=min(4, default_shard_count())) as pool:
            # map submits the whole group and observes every result; a failed
            # subprocess is a summary row, never a reason to cancel its peers.
            for _ in pool.map(run_stage, parallel):
                pass
    passed = bool(commands) and all(stage['status'] in ('passed', 'reported', 'skipped')
                                    for stage in summary['stages'])
    summary.update(status='passed' if passed else 'failed', exitCode=0 if passed else 1,
                   seconds=round(time.monotonic() - run_t0, 3))
    record()
    failed = [stage['name'] for stage in summary['stages'] if stage['status'] == 'failed']
    not_compared = [f"{stage['name']} ({stage['reason']})"
                    for stage in summary['stages'] if stage['status'] == 'not_compared']
    skipped = [stage['name'] for stage in summary['stages'] if stage['status'] == 'skipped']
    print(f'ci_preflight: summary: {summary["status"]}; {len(failed)} failed binding stage(s)'
          + (': ' + ', '.join(failed) if failed else '')
          + ('; NOT COMPARED: ' + ', '.join(not_compared) if not_compared else '')
          + ('; skipped: ' + ', '.join(skipped) if skipped else ''), flush=True)
    return summary['exitCode']


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output-dir', type=Path, default=ROOT / 'build-ci-preflight')
    parser.add_argument('--tier', choices=('all', 'fast', 'slow', 'github-only'), default='all')
    parser.add_argument('--check-docs-workflow', action='store_true')
    parser.add_argument('--self-test-docs-workflow', action='store_true')
    parser.add_argument('--check-ci-workflow', action='store_true')
    parser.add_argument('--check-actionlint-runner-labels', action='store_true')
    parser.add_argument('--check-runner-allowlist', action='store_true')
    parser.add_argument('--repository', default=RUNNER_ALLOWLIST_REPOSITORY,
                        help='owner/repo identity for the file-only runner-group mirror check')
    parser.add_argument('--rules-only', action='store_true',
                        help='run the data-only admission rules over a fetched .github tree')
    parser.add_argument('--workflows-dir', type=Path,
                        help='root containing the fetched .github layout for --rules-only')
    args = parser.parse_args()
    if args.rules_only:
        if args.workflows_dir is None:
            print('--rules-only requires --workflows-dir')
            return 1
        findings = admit_rule_findings(args.workflows_dir)
        for finding in findings:
            print(finding)
        if not findings:
            print('admission rules: fetched workflows accepted')
        return 1 if findings else 0
    if args.check_actionlint_runner_labels:
        findings = actionlint_runner_label_findings(ROOT)
        for finding in findings:
            print(finding)
        if not findings:
            print('actionlint runner labels: all literal self-hosted labels declared')
        return 1 if findings else 0
    if args.check_runner_allowlist:
        findings = []
        mirrors = {}
        for mirror_file in (RUNNER_ALLOWLIST_FILE, PROTECTED_RUNNER_ALLOWLIST_FILE):
            try:
                mirrors[mirror_file] = read_ci_text(ROOT / mirror_file, findings)
            except FileNotFoundError:
                mirrors[mirror_file] = None
            except OSError as error:
                print(f'{mirror_file}: cannot read mirror: {error}')
                return 1
        workflows = {}
        try:
            directory = ROOT / '.github/workflows'
            if not directory.is_dir():
                raise FileNotFoundError('workflow directory is missing')
            for path in sorted(directory.iterdir()):
                if path.suffix in ('.yml', '.yaml'):
                    workflows[path.name] = read_ci_text(path, findings)
        except OSError as error:
            print(f'.github/workflows: cannot read workflow files: {error}')
            return 1
        for mirror_file, prefix in ((RUNNER_ALLOWLIST_FILE, 'gke-'),
                                    (PROTECTED_RUNNER_ALLOWLIST_FILE, 'gkp-')):
            findings += runner_allowlist_findings(
                workflows, mirrors[mirror_file], args.repository,
                mirror_file=mirror_file, label_prefix=prefix)
        findings = list(dict.fromkeys(findings))
        for finding in findings:
            print(finding)
        failed = any(not finding.startswith('advisory:') for finding in findings)
        if not failed:
            print('runner allowlist: all gke/gkp workflow references declared')
        return 1 if failed else 0
    if args.check_ci_workflow:
        workflows = ROOT / '.github/workflows'
        named = ('ci.yml', 'native-live.yml', 'promote-baseline.yml', 'corpus-parity.yml',
                 'docs.yml', 'ci-post.yml', 'docs-post.yml')
        # Every file is read as stored: the lint must see a bare CR on disk.
        # A file that is not UTF-8 is a finding here, and the curl action is
        # read twice (as an action and as the native job's input): list it once.
        findings = []
        actions = {path.relative_to(ROOT).as_posix(): read_ci_text(path, findings)
                   for path in sorted((ROOT / '.github/actions').rglob('*'))
                   if path.name in ('action.yml', 'action.yaml') and path.is_file()}
        cmake = read_ci_text(ROOT / 'tests/CMakeLists.txt', findings)
        checked = ci_workflow_findings(
            read_ci_text(workflows / 'ci.yml', findings),
            read_ci_text(workflows / 'native-live.yml', findings),
            read_ci_text(workflows / 'promote-baseline.yml', findings),
            cmake,
            read_ci_text(workflows / 'corpus-parity.yml', findings),
            read_ci_text(workflows / 'docs.yml', findings),
            read_ci_text(workflows / 'ci-post.yml', findings),
            read_ci_text(workflows / 'docs-post.yml', findings),
            {path.name: read_ci_text(path, findings) for path in sorted(workflows.iterdir())
             if path.suffix in ('.yml', '.yaml') and path.name not in named},
            curl_action=read_ci_text(ROOT / '.github/actions/setup-live-curl/action.yml', findings),
            actions=actions)
        checked += pinned_slow_row_findings(ROOT, cmake)
        image_path = ROOT / '.github/engine-toolchain-image.txt'
        if (image_path.parent.is_symlink() or image_path.is_symlink() or not image_path.is_file()):
            findings.append('release prebuilt toolchain pin must be a regular source file')
        else:
            checked += release_prebuilt_image_findings(read_ci_text(image_path, findings, ROOT))
        helper_path = ROOT / 'scripts/build_prebuilt_bookworm.sh'
        if helper_path.parent.is_symlink() or helper_path.is_symlink() or not helper_path.is_file():
            findings.append('release prebuilt Bookworm helper must be a regular source file')
        else:
            checked += release_prebuilt_helper_findings(read_ci_text(helper_path, findings))
        consumer_path = ROOT / 'scripts/check_shipped_archive_runtime.sh'
        if (consumer_path.parent.is_symlink() or consumer_path.is_symlink()
                or not consumer_path.is_file()):
            findings.append('release prebuilt archive consumer must be a regular source file')
        else:
            try:
                consumer = read_ci_text(consumer_path, findings, ROOT)
            except OSError as error:
                findings.append(f'release prebuilt archive consumer cannot be read: {error}')
            else:
                checked += release_prebuilt_consumer_findings(consumer)
        findings = list(dict.fromkeys(findings + checked))
        for finding in findings:
            print(finding)
        if not findings:
            print('CI workflow contract: PR smoke, full events, docs-only skip, statuses, '
                  'fast/slow rows, runners and time limits OK')
        return 1 if findings else 0
    if args.check_docs_workflow or args.self_test_docs_workflow:
        findings = []
        workflow = _universal_newlines(read_ci_text(ROOT / '.github/workflows/docs.yml', findings))
        post = _universal_newlines(read_ci_text(ROOT / '.github/workflows/docs-post.yml', findings))
        if args.self_test_docs_workflow:
            code = docs_workflow_self_test(workflow, post)
            for finding in findings:
                print(finding)
            return 1 if findings else code
        findings += docs_workflow_findings(workflow, post)
        for finding in findings:
            print(finding)
        if not findings:
            print('docs workflow contract: PR builds and post-merge deployment ... OK')
        return 1 if findings else 0
    # Pin the linter contract as well as its CI download. No optional lint lane.
    version_check = [sys.executable, '-c',
                     'import subprocess,sys; '
                     'v=subprocess.check_output(["actionlint","-version"],text=True).splitlines()[0]; '
                     f'print("actionlint "+v); sys.exit(0 if v == {ACTIONLINT_VERSION!r} else 1)']
    output_dir = args.output_dir.resolve()
    return run_checks([*([('actionlint-version', version_check)] if args.tier != 'slow' else []),
                       *check_commands(ROOT, output_dir, tier=args.tier)],
                      output_dir)


if __name__ == '__main__':
    raise SystemExit(main())
