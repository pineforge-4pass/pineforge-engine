#!/usr/bin/env python3
"""Exercise preflight failure propagation with real child processes."""
import argparse
import contextlib
from concurrent.futures import ThreadPoolExecutor
import hashlib
import io
import inspect
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import threading
import unittest
from unittest import mock

import check_live_programs
import ci_preflight
import ci_verify
from ci_verifier_classes import select_test_ids, verifier_class_tier
from ci_run_unittest_shards import discover_test_ids
from ci_preflight import (AUTHZ_ALWAYS, AUTHZ_REFUSE_STEP, CORES,
                          DOCS_ONLY_SKIP, GITHUB_ONLY_SKIP, HEAVY_SKIP, HOSTED_MATRIX_RUNNER, JOB_COMMANDS,
                          PR_RUNNER, POST_RUNNER, MATRIX_LINUX_RUNNER, MATRIX_RUNNER,
                          NATIVE_EXCLUSION,
                          NATIVE_X86_ARTIFACT_DIR, NATIVE_X86_JOB, NATIVE_X86_RUN,
                          PREFLIGHT_IF, PROOF_JOBS, PR_PROOF_JOBS, PR_ARM_PROOF_JOBS,
                          RELEASE_RUNNER, PREBUILT_RUNNER, _jobs, check_commands,
                          ADMIT_MAX_DEPTH, ADMIT_MAX_FILE_BYTES, ADMIT_MAX_LINE, ADMIT_MAX_LINES,
                          ADMIT_MAX_TOTAL_BYTES, admit_rule_findings, admit_shape_findings,
                          admit_yaml_findings, gke_admit_workflow_findings,
                          ci_workflow_findings, gated_workflow_findings,
                          native_workflow_findings, run_checks)

ROOT = Path(__file__).resolve().parents[1]


def reader_run_timeout(environment):
    """The fake-gh reader runs under no deadline unless the operator names one.

    PINEFORGE_TEST_READER_TIMEOUT_SECONDS holds a positive number of seconds; unset, empty or 0 means no
    deadline. A genuine hang is caught by the CI's own no-new-output guard, not by a limit in this file.
    """
    value = environment.get('PINEFORGE_TEST_READER_TIMEOUT_SECONDS', '').strip()
    seconds = float(value) if value else 0.0
    return seconds if seconds > 0 else None


READER_RUN_TIMEOUT = reader_run_timeout(os.environ)


class ParallelCommand(tuple):
    """Exercise the opt-in protocol without depending on a new constructor."""

    parallel = True


GKE_32 = 'gke-32cpu-64gb-amd64'
GKE_16 = 'gke-16cpu-32gb-amd64'
GKE_ONDEMAND_32 = 'gke-ondemand-32cpu-64gb-amd64'
GKE_ONDEMAND_32_256 = 'gke-ondemand-32cpu-64gb-amd64-256gb'
GKE_16_128 = 'gke-16cpu-32gb-amd64-128gb'
GKE_16_256 = 'gke-16cpu-32gb-amd64-256gb'
GKE_8 = 'gke-8cpu-16gb-amd64'
GKE_ARM = 'gke-16cpu-32gb-arm64-128gb'
GKE_PR_32 = 'gke-32cpu-64gb-amd64'
GKE_PR_16 = 'gke-16cpu-32gb-amd64-128gb'
GKE_PR_8 = 'gke-8cpu-16gb-amd64'
GKE_2 = 'gke-2cpu-4gb-amd64'
GKE_4 = 'gke-4cpu-8gb-amd64'
GKP_2 = 'gkp-2cpu-4gb-amd64'
GKP_4 = 'gkp-4cpu-8gb-amd64'
GKP_PREBUILT = 'gkp-16cpu-32gb-amd64-128gb'
GKP_OD_4 = 'gkp-od-4cpu-8gb-amd64'
GKP_OD_PREBUILT = 'gkp-od-16cpu-32gb-amd64-128gb'
# Unadmitted release labels remain negative routing fixtures.
GKP_BOOKWORM = 'gkp-16cpu-32gb-amd64'
GKP_ARM64 = 'gkp-16cpu-32gb-arm64'
RETIRED_VM_LABELS = tuple('pf-gcp-' + suffix for suffix in ('main', 'post'))
# The GKE_* / GKP_* literals above stay as legacy-label fixtures for the negative
# routing tests. Current jobs use hosted images; the exact prior release forms
# keep their protected GKP labels in explicit rollback inputs.
HOSTED_X86 = 'ubuntu-24.04'
HOSTED_ARM = 'ubuntu-24.04-arm'
# The retired PR fleet array stays a negative fixture: no job may select it.
LEGACY_PR_RUNNER = '["self-hosted","pf-gcp-pr"]'
EXPECTED_GKP_JOBS = {
    'release.yml': {'release': GKP_OD_4, 'notify-hub': GKP_OD_4, 'prebuilt': GKP_OD_PREBUILT},
}
NATIVE_RUNNER = '${{ matrix.runner }}'
EXPECTED_LIGHT_GKE_JOBS = {
    'ci-post.yml': dict.fromkeys(('authz', 'changes', 'build-gate'), HOSTED_X86),
    'native-live.yml': dict.fromkeys(
        ('authz', 'native-live-native', 'native-live-gate'), HOSTED_X86),
    'corpus-parity.yml': {'authz': HOSTED_X86},
    'docs-post.yml': {'authz': HOSTED_X86},
    'release-ruleset-probe.yml': {'authz': HOSTED_X86},
    'promote-baseline.yml': {'promote-guard': HOSTED_X86},
}
EXPECTED_GKE_JOBS = {
    'gke-pr.yml': {'preflight': HOSTED_X86, 'build': HOSTED_X86, 'build-debug': HOSTED_X86,
                   NATIVE_X86_JOB: HOSTED_X86,
                   'build-arm': HOSTED_ARM,
                   'corpus-parity-subset': HOSTED_X86},
    'ci-post.yml': {'preflight': HOSTED_X86, NATIVE_X86_JOB: HOSTED_X86,
                    'smoke': HOSTED_X86, 'smoke-arm': HOSTED_ARM, 'sanitizers': HOSTED_X86},
    'corpus-parity.yml': {'corpus-parity': HOSTED_X86, 'corpus-parity-subset': HOSTED_X86},
    'native-live.yml': {'native-live': NATIVE_RUNNER, 'native-live-shards': HOSTED_X86},
}
PR_SLOW_FLAG = "${{ github.event_name == 'pull_request' && '--exclude-label slow' || '' }}"
EXPECTED_PR_SLOW_ROWS = (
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
PR_SLOW_ROWS_FINDING = 'measured slow rows must keep one pinned CMake label list'
# ci_workflow_findings' arguments, in order.
CI_SOURCES = ('.github/workflows/ci.yml', '.github/workflows/native-live.yml',
              '.github/workflows/promote-baseline.yml', 'tests/CMakeLists.txt',
              '.github/workflows/corpus-parity.yml', '.github/workflows/docs.yml',
              '.github/workflows/ci-post.yml', '.github/workflows/docs-post.yml')
RELEASE_MATRIX_FINDING = ('release.yml prebuilt must use exactly the isolated Linux x64 '
                          'and hosted ARM matrix')
CI_JOB_IDS = ('authz',)
GKE_PR_JOB_IDS = ('admit', 'preflight', NATIVE_X86_JOB, 'build', 'build-debug', 'build-arm',
                  'corpus-parity-subset', 'legs', 'result')
GKE_PROOF_IF = ("${{ needs.admit.outputs.allowed == 'true' && "
                "needs.admit.outputs.docs_only != 'true' && "
                "needs.admit.outputs.github_only != 'true' }}")
POST_CI_JOB_IDS = ('authz', 'changes', 'preflight', NATIVE_X86_JOB, 'smoke', 'smoke-arm',
                   'sanitizers', 'corpus-parity-subset', 'build-gate')
NATIVE_HOSTED_RUNNERS = {'authz': HOSTED_X86, 'native-live': NATIVE_RUNNER,
                         'native-live-shards': HOSTED_X86,
                         'native-live-native': HOSTED_X86, 'native-live-gate': HOSTED_X86}
FLEET_JOB_IDS = {
    'ci.yml': ('authz',),
    'gke-pr.yml': GKE_PR_JOB_IDS,
    'ci-post.yml': ('authz', 'changes', 'preflight', 'smoke', 'smoke-arm', NATIVE_X86_JOB,
                    'sanitizers', 'build-gate'),
    'native-live.yml': ('authz', 'native-live', 'native-live-shards', 'native-live-native', 'native-live-gate'),
    'corpus-parity.yml': ('authz', 'corpus-parity', 'corpus-parity-subset'),
    'docs.yml': ('authz', 'build'),
    'rerun-preempted.yml': ('rerun',),
    'docs-post.yml': ('authz', 'build'),
    'release.yml': ('release', 'prebuilt', 'notify-hub'),
    'release-ruleset-probe.yml': ('authz', 'probe'),
    'promote-baseline.yml': ('promote',),
}
LIGHT_JOB_IDS = {
    'ci.yml': ('authz',),
    'gke-pr.yml': ('admit', 'legs', 'result'),
    'ci-post.yml': ('authz', 'changes', 'build-gate'),
    'corpus-parity.yml': ('authz',),
    'docs.yml': ('authz', 'build'),
    'rerun-preempted.yml': ('rerun',),
    'docs-post.yml': ('authz',),
    'native-live.yml': ('authz', 'native-live-native', 'native-live-gate'),
    'release-ruleset-probe.yml': ('authz',),
}
# ci-post's proof jobs that only a classified docs-only push may skip (every CI
# round fits 15 minutes: the smoke legs and the subset parity; the full suites
# run in the lab's verify).
POST_SKIPPABLE_JOBS = ('smoke', 'smoke-arm', 'sanitizers', 'corpus-parity-subset')
PREFLIGHT_RUN = 'python3 scripts/ci_preflight.py --output-dir build-ci-preflight --tier fast'
PROMOTION_AUTHORIZATION_STEP = 'Only our own merged pull requests and dispatches promote the baseline'
RULESETS_PROBE_FINDING = (
    'release-ruleset-probe.yml must keep the dispatch-only read-only probe '
    'with the same release App token')
RULESETS_PROBE_REF_FINDING = (
    'release-ruleset-probe.yml probe must refuse a dispatch ref other than '
    'refs/heads/main as its first step before minting the App token or checkout')
RULESETS_PROBE_WORKFLOW = '''name: Release ruleset probe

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


def job_script(ci, job, step_name=None):
    """A job's run block, exactly as the runner receives it."""
    body = _jobs(ci)[job]
    if step_name is not None:
        body = ci_preflight._step_named(ci_preflight._steps(body), '      - name: ' + step_name)
    lines = body.split('\n')
    start = next(index for index, line in enumerate(lines) if line.strip() == 'run: |')
    depth = len(lines[start + 1]) - len(lines[start + 1].lstrip(' '))
    script = []
    for line in lines[start + 1:]:
        if line.strip() and len(line) - len(line.lstrip(' ')) < depth:
            break
        script.append(line[depth:])
    return '\n'.join(script).rstrip('\n') + '\n'


def announce_compare_fixture_paths(*paths):
    """Refuse protected names before opening fixture or command inputs."""
    forbidden = tuple(Path.home() / name for name in (
        '.config/zsh/keys', '.ssh', '.aws', '.codex', '.config/pineforge'))
    announced = []
    for path in paths:
        candidate = Path(path).absolute()
        for resolved in (False, True):
            if resolved:
                candidate = candidate.resolve()
            if (any(part.endswith('.env') for part in candidate.parts)
                    or any(candidate == root or root in candidate.parents
                           for root in forbidden)):
                raise ValueError(f'refusing compare fixture path by name: {candidate}')
        announced.append(str(candidate))
    print('compare fixture follows: ' + ', '.join(announced), flush=True)


def in_job(workflow, job, before, after):
    """Replace the first `before` inside job `job` (anywhere when job is None)."""
    start = 0 if job is None else workflow.index(f'\n  {job}:')
    if job is not None and before not in _jobs(workflow)[job]:
        raise AssertionError(f'{before!r} is not in job {job}')
    at = workflow.index(before, start)
    return workflow[:at] + after + workflow[at + len(before):]


def ready_pr(condition):
    """Keep the draft guard when mutating another PR job condition."""
    if not condition.startswith('${{ ') or not condition.endswith(' }}'):
        raise AssertionError(f'not a workflow condition: {condition!r}')
    return '${{ !github.event.pull_request.draft && (' + condition[4:-3] + ') }}'


def in_step(workflow, job, name, before, after):
    """Mutate the named real step, even when another step shares a line."""
    step = ci_preflight._step_named(ci_preflight._steps(_jobs(workflow)[job]),
                                    '      - name: ' + name)
    if not step or before not in step:
        raise AssertionError(f'{before!r} is not in step {name}')
    return workflow.replace(step, step.replace(before, after, 1), 1)


def hosted_matrix_release_workflow(workflow):
    """Retain #768's exact matrix form as a rollback input, distinct from Option C."""
    if 'prebuilt' in _jobs(workflow):
        return workflow
    start = workflow.index('  prebuilt-x86:\n')
    end = workflow.index('  # Notify the pineforge-release', start)
    header = ('    needs: release\n    permissions:\n'
              '      contents: write   # gh release upload\n'
              + ci_preflight.RELEASE_STRATEGY
              + '    runs-on: ${{ matrix.runner }}\n\n    steps:\n')
    workflow = (workflow[:start] + '  prebuilt:\n' + header
                + ci_preflight.RELEASE_PREBUILT_STEPS + '\n' + workflow[end:])
    workflow = workflow.replace('permissions:\n  contents: read\n',
                                'permissions:\n  contents: write\n', 1)
    for job in ('release', 'notify-hub'):
        body = _jobs(workflow)[job]
        changed = re.sub(r'^    permissions:\n      contents: (read|write)\n',
                         '', body, count=1, flags=re.MULTILINE)
        workflow = workflow.replace(body, changed, 1)
    return workflow.replace('    needs: [release, upload]\n',
                            '    needs: [release, prebuilt]\n', 1)


def legacy_release_workflow(workflow):
    """Keep the isolated-form fixtures after the shipped workflow moves hosted."""
    workflow = hosted_matrix_release_workflow(workflow)
    for job in ('release', 'notify-hub'):
        workflow = in_job(workflow, job, runner_declaration(HOSTED_X86),
                          runner_declaration(RELEASE_RUNNER))
    return in_job(workflow, 'prebuilt',
                  ci_preflight.RELEASE_PREBUILT_ARCHIVE_GLIBC_STEPS,
                  ci_preflight.RELEASE_PREBUILT_LEGACY_GLIBC_STEP)


def routed_line(before, value):
    """Keep the CI matrix's JSON string shape when replacing a literal array."""
    if before.startswith('    runs-on:'):
        return runner_declaration(value)
    if before.startswith("            runner: '") and value.startswith('['):
        value = "'" + value + "'"
    return before.split(': ', 1)[0] + ': ' + value + '\n'


def site_runner(name, job, fleet):
    if fleet == 'gke':
        return EXPECTED_GKE_JOBS[name][job]
    if fleet == 'gkp':
        return EXPECTED_GKP_JOBS[name][job]
    return {'pr': PR_RUNNER, 'post': POST_RUNNER, 'main': RELEASE_RUNNER}[fleet]


class WorkflowActionPins(unittest.TestCase):
    """Check the actual workflow and composite-action references."""

    def action_sources(self):
        paths = sorted(path for path in (ROOT / '.github/workflows').iterdir()
                       if path.suffix in ('.yml', '.yaml'))
        for name in ('action.yml', 'action.yaml'):
            paths.extend(sorted((ROOT / '.github/actions').rglob(name)))
        # The bytes as stored, decoded as preflight decodes them: read_text()
        # would turn a bare CR into LF before the lint ever saw it.
        return {str(path.relative_to(ROOT)): path.read_bytes().decode('utf-8')
                for path in paths}

    def third_party_uses(self, sources=None):
        if sources is None:
            sources = self.action_sources()
        findings = []
        references = [(Path(name), number, reference, comment)
                      for name, number, reference, comment in
                      ci_preflight.action_uses(sources, findings=findings)
                      if not reference.startswith(ci_preflight.ACTION_PIN_EXEMPT_PREFIXES)]
        self.assertEqual(findings, [], '\n'.join(findings))
        self.assertTrue(references, 'no third-party action references were checked')
        return references

    def assert_full_commit_sha(self, reference):
        self.assertRegex(reference, ci_preflight.ACTION_PIN_SHA)

    def assert_version_comment(self, comment):
        self.assertRegex(comment, ci_preflight.ACTION_PIN_COMMENT)

    def test_third_party_actions_use_full_commit_shas(self):
        for path, number, reference, _ in self.third_party_uses():
            with self.subTest(path=str(path), line=number):
                self.assert_full_commit_sha(reference)

    def test_third_party_actions_have_version_comments(self):
        for path, number, _, comment in self.third_party_uses():
            with self.subTest(path=str(path), line=number):
                self.assert_version_comment(comment)

    def test_real_tree_helper_accepts_lint_scalar_grammar(self):
        reference = 'actions/checkout@11d5960a326750d5838078e36cf38b85af677262'
        for value in (f'"{reference}" # v4.4.0', f"'{reference}' # v4.4.0",
                      'docker://alpine:3.20', f'{reference} # v4.4.0-rc.1'):
            with self.subTest(value=value):
                # Retain a third-party row when the second row is exempt.
                sources = {'.github/workflows/grammar.yml':
                           f'- uses: {reference} # v4.4.0\n- uses: {value}\n'}
                self.assertEqual(ci_preflight.action_pin_findings(sources), [])
                rows = self.third_party_uses(sources)
                expected = [reference] if value.startswith('docker://') else [reference, reference]
                self.assertEqual([row[2] for row in rows], expected)
                for _, _, parsed, comment in rows:
                    self.assert_full_commit_sha(parsed)
                    self.assert_version_comment(comment)
        # The shared real-tree assertions must still reject these mutations.
        path = '.github/workflows/grammar.yml'
        for _, _, reference, _ in self.third_party_uses(
                {path: '- uses: actions/checkout@main # v4.4.0\n'}):
            with self.assertRaises(AssertionError):
                self.assert_full_commit_sha(reference)
        for _, _, _, comment in self.third_party_uses(
                {path: '- uses: actions/checkout@0123456789abcdef0123456789abcdef01234567\n'}):
            with self.assertRaises(AssertionError):
                self.assert_version_comment(comment)

    def test_real_tree_helper_refuses_unsupported_uses_shapes(self):
        path = '.github/workflows/grammar.yml'
        text = ('- uses: actions/checkout@0123456789abcdef0123456789abcdef01234567 # v4.4.0\n'
                '- {uses: actions/checkout@main}\n')
        expected = (f'{path}:2: unsupported YAML construct in a workflow (flow mappings): '
                    "rewrite it in plain block style; '- {uses: actions/checkout@main}'")
        with self.assertRaises(AssertionError) as failure:
            self.third_party_uses({path: text})
        self.assertIn(expected, str(failure.exception))

    def test_every_real_action_source_has_zero_findings(self):
        sources = self.action_sources()
        self.assertTrue(any(name.startswith('.github/workflows/') for name in sources))
        self.assertTrue(any(name.startswith('.github/actions/') for name in sources))
        self.assertEqual(ci_preflight.action_pin_findings(sources), [])
        # Keep the complete population and a valid pin while introducing a
        # hidden key: zero findings must mean the grammar was checked too.
        path = '.github/workflows/grammar-control.yml'
        line = r'- "\u0075ses": actions/checkout@main'
        changed = {**sources, path: (
            '- uses: actions/checkout@0123456789abcdef0123456789abcdef01234567 # v4.4.0\n'
            + line + '\n')}
        self.assertEqual(ci_preflight.action_pin_findings(changed), [
            f'{path}:2: unsupported YAML construct in a workflow (quoted keys): '
            f'rewrite it in plain block style; {line!r}'])


class AppTokenEnvironments(unittest.TestCase):
    """Exercise the existing contract entrypoint, including its file loader."""

    WORKFLOW = 'app-token-guard.yml'
    # CiFileLoading.make_tree reads these two names from the test it is lent to.
    CONFIG = '.github/actionlint.yaml'
    CMAKE = 'tests/CMakeLists.txt'
    SHA = '0123456789abcdef0123456789abcdef01234567'
    STEP = ('      - uses: actions/create-github-app-token@' + SHA + ' # v1.12.0\n')

    @classmethod
    def workflow(cls, environment='', steps=None):
        return ('on: workflow_dispatch\njobs:\n  mint:\n'
                f'    runs-on: {POST_RUNNER}\n' + environment
                + '    steps:\n' + (cls.STEP if steps is None else steps))

    @staticmethod
    def finding(name, job='mint'):
        return (f'{name} job {job}: App-token minting/private-key use requires a '
                'literal, non-empty environment; review other minting methods by hand')

    def app_findings(self, workflows, *, checker=None):
        # This entrypoint exists on main. Missing policy must yield a
        # missing finding, never an import/setup error for a new helper.
        sources = [(ROOT / path).read_text() for path in CI_SOURCES]
        checker = ci_workflow_findings if checker is None else checker
        findings = checker(*sources, others=workflows)
        return [finding for finding in findings if ': App-token ' in finding
                and any(finding.startswith(f'{name} job ') for name in workflows)]

    def assert_refused(self, workflow, *, checker=None):
        self.assertEqual(self.app_findings({self.WORKFLOW: workflow}, checker=checker),
                         [self.finding(self.WORKFLOW)])

    def test_mint_action_requires_environment_at_every_ref(self):
        for ref in (self.SHA, 'v1', 'v2', 'main'):
            for quote in ('', '"', "'"):
                with self.subTest(ref=ref, quote=quote):
                    steps = ('      - name: Obtain installation credential\n'
                             f'        uses: {quote}actions/create-github-app-token@{ref}'
                             f'{quote} # v1.12.0\n')
                    self.assert_refused(self.workflow(steps=steps))

    def test_tibdex_mint_action_requires_environment_whatever_feeds_its_key(self):
        for ref in (self.SHA, 'v1', 'main'):
            for quote in ('', '"', "'"):
                for key_source in ('vars.APP_KEY', 'inputs.key', 'secrets.RELEASE_PEM'):
                    with self.subTest(ref=ref, quote=quote, key_source=key_source):
                        steps = ('      - name: Obtain installation credential\n'
                                 f'        uses: {quote}tibdex/github-app-token@{ref}{quote}\n'
                                 '        with:\n'
                                 f'          app_id: 1\n          key: ${{{{ {key_source} }}}}\n')
                        self.assert_refused(self.workflow(steps=steps))
                        self.assertEqual(self.app_findings({self.WORKFLOW: self.workflow(
                            '    environment: release\n', steps=steps)}), [])

    def test_literal_names_and_mapping_names_have_removal_controls(self):
        for environment in (
                '    environment: release\n',
                '    environment: 1a\n',
                '    environment: "release-bot" # automatic\n',
                "    environment: 'release'\n",
                '    environment:\n      name: release\n',
                '    environment:\n      name: "release-bot"\n'
                '      url: ${{ steps.deploy.outputs.url }}\n'):
            with self.subTest(environment=environment):
                self.assertEqual(self.app_findings(
                    {self.WORKFLOW: self.workflow(environment)}), [])
                self.assert_refused(self.workflow())

    def test_empty_expression_and_non_name_environments_are_refused(self):
        for environment in (
                '    environment:\n',
                '    environment: ""\n',
                "    environment: ''\n",
                '    environment: "   "\n',
                '    environment: null\n',
                '    environment: ~\n',
                '    environment: false\n',
                '    environment: 123\n',
                '    environment: .5\n',
                '    environment: 0x10\n',
                '    environment: {}\n',
                '    environment: []\n',
                '    environment: ${{ inputs.environment }}\n',
                '    environment: "release-${{ github.ref_name }}"\n',
                "    environment: ${{ 'release' }}\n",
                '    environment:\n      name:\n',
                '    environment:\n      name: ""\n',
                '    environment:\n      name: ${{ inputs.environment }}\n',
                '    environment:\n      url: https://example.com\n',
                '    environment:\n      name:\n        nested: release\n',
                '    environment: release\n    environment: release-bot\n',
                '    environment:\n      name: release\n      name: release-bot\n',
                '    environment: {name: release}\n'):
            with self.subTest(environment=environment):
                self.assert_refused(self.workflow(environment))

    def test_each_job_and_each_workflow_needs_its_own_environment(self):
        safe = self.workflow('    environment: release\n')
        second = self.workflow().replace('  mint:', '  later:', 1)
        second = second.replace('jobs:\n', 'jobs:\n  ordinary:\n'
                                f'    runs-on: {POST_RUNNER}\n'
                                '    steps:\n      - run: "true"\n', 1)
        workflows = {self.WORKFLOW: safe, 'second-app-token.yaml': second}
        self.assertEqual(self.app_findings(workflows),
                         [self.finding('second-app-token.yaml', 'later')])
        same_file = safe + second.split('jobs:\n', 1)[1]
        self.assertEqual(self.app_findings({self.WORKFLOW: same_file}),
                         [self.finding(self.WORKFLOW, 'later')])

    def test_quoted_environment_keys_do_not_hide_empty_names(self):
        for key in ('"environment"', "'environment'"):
            with self.subTest(key=key):
                text = self.workflow(f'    {key}: ""\n')
                self.assert_refused(text)
                # Existing YAML policy explicitly refuses even a quoted key
                # with a literal value; it cannot silently skip that job.
                accepted_name = self.workflow(f'    {key}: release\n')
                path = f'.github/workflows/{self.WORKFLOW}'
                self.assertIn(ActionPins.unsupported_finding(
                    path, 5, f'{key}: release', 'quoted keys'),
                    ci_preflight.action_pin_findings({path: accepted_name}))

    def test_flow_jobs_and_steps_are_explicit_yaml_refusals(self):
        path = f'.github/workflows/{self.WORKFLOW}'
        for text, number, source in (
                ('on: workflow_dispatch\njobs: {mint: {steps: ['
                 '{uses: actions/create-github-app-token@v2}]}}\n', 2,
                 'jobs: {mint: {steps: [{uses: actions/create-github-app-token@v2}]}}'),
                (self.workflow(steps='      - {uses: actions/create-github-app-token@v2}\n'),
                 6, '- {uses: actions/create-github-app-token@v2}')):
            with self.subTest(source=source):
                self.assertIn(ActionPins.unsupported_finding(path, number, source),
                              ci_preflight.action_pin_findings({path: text}))
        # The supported spelling must also refuse the missing environment.
        self.assert_refused(self.workflow())

    def test_private_key_handoffs_to_other_actions_and_scripts_are_refused(self):
        for steps in (
                '      - uses: example/installation-token@' + self.SHA + ' # v1.0.0\n'
                '        with:\n          private-key: ${{ secrets.RELEASE_PEM }}\n',
                '      - uses: example/installation-token@' + self.SHA + ' # v1.0.0\n'
                '        with:\n          private_key: ${{ secrets.RELEASE_PEM }}\n',
                '      - run: python3 mint.py\n'
                '        env:\n          APP_KEY: ${{ secrets.PINEFORGE_APP_PRIVATE_KEY }}\n',
                '      - run: python3 mint.py\n'
                "        env:\n          APP_KEY: ${{ secrets['PINEFORGE_APP_PRIVATE_KEY'] }}\n",
                '      - run: python3 mint.py\n'
                '        env:\n          APP_KEY: ${{ secrets . PINEFORGE_APP_PRIVATE_KEY }}\n',
                '      - run: python3 mint.py\n'
                '        env:\n          PRIVATE_KEY: ${{ secrets.RELEASE_PEM }}\n',
                '      - run: |\n'
                '          python3 mint.py --private-key "${{ secrets.RELEASE_PEM }}"\n',
                '      - run: python3 mint.py\n'
                '        env:\n          PRIVATE_KEY: |\n'
                '            ${{ secrets.RELEASE_PEM }}\n'):
            with self.subTest(steps=steps):
                self.assert_refused(self.workflow(steps=steps))
                self.assertEqual(self.app_findings({self.WORKFLOW: self.workflow(
                    '    environment: release\n', steps=steps)}), [])

    def test_inherited_private_key_and_script_mint_indicators_are_refused(self):
        inherited = self.workflow(steps='      - run: python3 mint.py\n').replace(
            'jobs:\n', 'env:\n  APP_KEY: ${{ secrets.PINEFORGE_APP_PRIVATE_KEY }}\njobs:\n', 1)
        self.assert_refused(inherited)
        for command in (
                'gh api --method POST "app/installations/$APP_INSTALLATION/access_tokens"',
                'curl -X POST "https://api.github.com/app/installations/123/access_tokens"',
                "const auth = createAppAuth({appId, privateKey});",
                'integration = GithubIntegration(app_id, private_key)',
                'auth = github.Auth.AppAuth(app_id, private_key)'):
            with self.subTest(command=command):
                self.assert_refused(self.workflow(steps='      - run: |\n          '
                                                 + command + '\n'))

    def test_ordinary_jobs_and_commented_action_names_do_not_need_environment(self):
        ordinary = self.workflow(steps=(
            '      # - uses: actions/create-github-app-token@v2\n'
            '      - run: |\n'
            '          echo "uses: actions/create-github-app-token@v2"\n'
            '        env:\n          GH_TOKEN: ${{ secrets.GITHUB_TOKEN }}\n'))
        self.assertEqual(self.app_findings({self.WORKFLOW: ordinary}), [])
        self.assert_refused(self.workflow())

    def test_second_workflow_files_are_discovered_by_the_ci_entrypoint(self):
        tree = CiFileLoading.make_tree(self)
        for name in ('second-app-token.yml', 'second-app-token.yaml'):
            with self.subTest(name=name):
                (tree / '.github/workflows' / name).write_text(self.workflow())
                code, output = CiFileLoading.run_stage(tree, '--check-ci-workflow')
                self.assertIn(self.finding(name), output.splitlines())
                self.assertEqual(code, 1, output)

    def test_disabling_or_loosening_the_guard_breaks_the_regression_assertion(self):
        self.assert_refused(self.workflow())
        source = inspect.getsource(ci_workflow_findings)
        guard = '    findings += app_token_environment_findings(workflows)\n'
        self.assertEqual(source.count(guard), 1)
        namespace = dict(ci_workflow_findings.__globals__)
        exec(compile(source.replace(guard, '', 1),
                     '<app-token-environment-check-removed>', 'exec'), namespace)
        with self.assertRaises(AssertionError):
            self.assert_refused(self.workflow(), checker=namespace['ci_workflow_findings'])
        source = inspect.getsource(ci_preflight.app_token_environment_findings)
        guard = '            if not _literal_job_environment(body):\n'
        self.assertEqual(source.count(guard), 1)
        mutant = source.replace(guard,
                                "            if not _job_values(body, 'environment'):\n", 1)
        exec(compile(mutant, '<app-token-environment-check-loosened>', 'exec'), namespace)
        exec(compile(inspect.getsource(ci_workflow_findings),
                     '<contract-with-loosened-environment-check>', 'exec'), namespace)
        with self.assertRaises(AssertionError):
            self.assert_refused(self.workflow('    environment: ${{ inputs.environment }}\n'),
                                checker=namespace['ci_workflow_findings'])

    def test_real_minting_jobs_have_exactly_the_inventoried_environments(self):
        expected = {
            ('release.yml', 'release'): ['release'],
            ('release.yml', 'notify-hub'): ['release'],
            ('release-ruleset-probe.yml', 'probe'): ['release'],
            ('promote-baseline.yml', 'promote'): ['release-bot'],
        }
        actual = {(path.name, job): ci_preflight._job_values(body, 'environment')
                  for path in sorted((ROOT / '.github/workflows').iterdir())
                  if path.suffix in ('.yml', '.yaml')
                  for job, body in _jobs(path.read_text()).items()
                  if ci_preflight._job_values(body, 'environment')}
        self.assertEqual(actual, expected)


class ProtectedGkeRunners(unittest.TestCase):
    """Protected routing is an exact job inventory, never a label-family exemption."""

    def workflows(self, *, legacy_release=False):
        workflows = {path.name: path.read_text()
                     for path in (ROOT / '.github/workflows').glob('*.yml')}
        workflows['release.yml'] = hosted_matrix_release_workflow(workflows['release.yml'])
        if legacy_release:
            workflows['release.yml'] = legacy_release_workflow(workflows['release.yml'])
        return workflows

    def test_gkp_inventory_and_matrix(self):
        self.assertEqual(ci_preflight.GKP_JOB_RUNNERS, EXPECTED_GKP_JOBS)
        workflows = self.workflows(legacy_release=True)
        self.assertEqual(ci_preflight.runner_findings(workflows), [])
        for name, jobs in EXPECTED_GKP_JOBS.items():
            for job, label in jobs.items():
                body = _jobs(workflows[name])[job]
                if job == 'prebuilt':
                    self.assertEqual(ci_preflight._matrix_rows(body), [
                        {'triple': 'linux-x86_64', 'runner': GKP_OD_PREBUILT},
                        {'triple': 'linux-aarch64', 'runner': 'ubuntu-22.04-arm'},
                    ])
                else:
                    self.assertEqual(ci_preflight._job_values(body, 'runs-on', unquote=False),
                                     [label])

    def test_plain_private_key_documentation_keeps_effective_token_scopes(self):
        workflows = self.workflows()
        self.assertEqual(ci_preflight.runner_findings(workflows), [])
        for name, job in (('promote-baseline.yml', 'promote-guard'),
                          ('ci-post.yml', 'authz')):
            workflow = workflows[name]
            body = _jobs(workflow)[job]
            for documentation in (
                    '# secrets PINEFORGE_APP_ID + PINEFORGE_APP_PRIVATE_KEY\n',
                    '# private-key inputs are documented here, not supplied.\n'):
                with self.subTest(workflow=name, documentation=documentation):
                    changed = documentation + workflow
                    self.assertNotEqual(changed, workflow)
                    self.assertEqual(_jobs(changed)[job], body)
                    self.assertFalse(ci_preflight._holds_credentials(
                        changed, body, effective_permissions=True))
                    self.assertEqual(ci_preflight.runner_findings(
                        {**workflows, name: changed}), [])
            for reference in ('secrets.DEPLOY_TOKEN', "secrets['DEPLOY_TOKEN']",
                              'secrets[inputs.secret_name]'):
                with self.subTest(workflow=name, reference=reference):
                    changed = in_job(
                        workflow, job, '    steps:\n',
                        '    env:\n      TOKEN: ${{ ' + reference + ' }}\n'
                        '    steps:\n')
                    self.assertNotEqual(changed, workflow)
                    changed_body = _jobs(changed)[job]
                    self.assertTrue(ci_preflight._holds_credentials(
                        changed, changed_body, effective_permissions=True))
                    self.assertIn(f'{name} job {job} must not expose credentials '
                                  'on a pinned verification job',
                                  ci_preflight.runner_findings({**workflows, name: changed}))

        for reference in ('secrets.DEPLOY_TOKEN', "secrets['DEPLOY_TOKEN']",
                          'secrets[inputs.secret_name]', 'toJSON(secrets)'):
            with self.subTest(workflow='release.yml', reference=reference):
                changed = '# ${{ ' + reference + ' }}\n' + workflows['release.yml']
                self.assertNotEqual(changed, workflows['release.yml'])
                changed_body = _jobs(changed)['prebuilt']
                self.assertFalse(ci_preflight._holds_credentials(
                    changed, changed_body, effective_permissions=True))
                self.assertTrue(ci_preflight._holds_credentials(
                    changed, changed_body, effective_permissions=True, strict=True))
                self.assertIn(
                    'release.yml job prebuilt must keep production credentials '
                    'on a hosted standard runner',
                    ci_preflight.runner_findings(
                        {**workflows, 'release.yml': changed}))

    def test_gkp_needs_group15_mirror(self):
        workflows = self.workflows(legacy_release=True)
        mirror_file = '.github/runner-group-15-allowlist.txt'
        actual_mirror = (ROOT / mirror_file).read_text()
        self.assertEqual([line for line in actual_mirror.splitlines()
                          if line.strip() and not line.lstrip().startswith('#')], [])
        # Legacy routing still requires its mirror entry when restored.
        mirror = ''.join(f'{ci_preflight.RUNNER_ALLOWLIST_REPOSITORY}/.github/workflows/'
                         f'{name}@refs/heads/main\n' for name in sorted(EXPECTED_GKP_JOBS))
        repository = ci_preflight.RUNNER_ALLOWLIST_REPOSITORY
        entries = [line for line in mirror.splitlines() if line and not line.startswith('#')]
        self.assertEqual(entries, sorted(
            f'{repository}/.github/workflows/{name}@refs/heads/main'
            for name in EXPECTED_GKP_JOBS))
        self.assertEqual(ci_preflight.runner_allowlist_findings(
            workflows, mirror, repository, mirror_file=mirror_file, label_prefix='gkp-'), [])
        for name in EXPECTED_GKP_JOBS:
            reference = f'{repository}/.github/workflows/{name}@refs/heads/main'
            changed = mirror.replace(reference + '\n', '', 1)
            findings = ci_preflight.runner_allowlist_findings(
                workflows, changed, repository, mirror_file=mirror_file, label_prefix='gkp-')
            for label in sorted(set(EXPECTED_GKP_JOBS[name].values())):
                self.assertIn(f'{name}: label "{label}" requires mirror line "{reference}"; '
                              'the org runner group must contain it before merge', findings)
        self.assertEqual(ci_preflight.runner_allowlist_findings(
            workflows, None, repository, mirror_file=mirror_file, label_prefix='gkp-'),
            [f'{mirror_file}: mirror file is missing'])

    def test_gkp_refuses_wrong_runners(self):
        workflows = self.workflows(legacy_release=True)
        self.assertEqual(ci_preflight.runner_findings(workflows), [])
        for name, jobs in EXPECTED_GKP_JOBS.items():
            for job, label in jobs.items():
                before = (f'            runner: {label}\n' if job == 'prebuilt'
                          else runner_declaration(label))
                self.assertEqual(_jobs(workflows[name])[job].count(before), 1)
                # Each fixture names its policy independently of the producer's
                # route detection, runner tables and returned findings.
                for wrong, policy in (
                        (GKP_2, 'protected'), (GKP_4, 'protected'),
                        (GKP_PREBUILT, 'protected'), (GKP_OD_4, 'protected'),
                        (GKP_OD_PREBUILT, 'protected'),
                        (GKP_BOOKWORM, 'protected'), (GKP_ARM64, 'protected_shape'),
                        ('gkp-od-8cpu-16gb-amd64', 'protected'),
                        ('gkp-od-16cpu-32gb-amd64', 'protected'),
                        ('gkp-od-16cpu-32gb-arm64-128gb', 'protected_shape'),
                        ('gkp-8cpu-16gb-amd64', 'protected'),
                        (GKE_2, 'gke'), ('ubuntu-24.04', 'hosted'),
                        (f'["self-hosted","{label}"]', 'protected_shape'),
                        (f'"{label}"', 'protected_shape'),
                        ('${{ inputs.runner }}', 'dynamic')):
                    if wrong == label:
                        continue
                    with self.subTest(workflow=name, job=job, runner=wrong):
                        after = routed_line(before, wrong)
                        changed = in_job(workflows[name], job, before, after)
                        self.assertNotEqual(changed, workflows[name])
                        self.assertIn(after, _jobs(changed)[job])
                        if (name, job, wrong) == ('release.yml', 'release', HOSTED_X86) or (
                                name, job, wrong) == ('release.yml', 'notify-hub', HOSTED_X86):
                            self.assertIn(
                                'release.yml release and notify-hub must use the same '
                                'hosted or isolated runner form',
                                ci_preflight.runner_findings({**workflows, name: changed}))
                            continue
                        prefix = f'{name} job {job}'
                        credential_finding = (f'{prefix} must keep production credentials '
                                              'on a hosted standard runner')
                        fixture_role = 'token-only' if job == 'prebuilt' else 'credentialed'
                        if fixture_role == 'token-only':
                            # Only the x64 matrix row changes; runs-on stays a
                            # matrix expression and loses its exact admission.
                            expected = [RELEASE_MATRIX_FINDING]
                        else:
                            suffix = '' if name == 'docs-post.yml' else ' (isolated release)'
                            expected = [f'{prefix} must run on {label}{suffix}']
                            if policy != 'hosted':
                                expected.append(credential_finding)
                        if policy in ('protected', 'protected_shape'):
                            expected.append(f'{prefix} may use protected GKE routing '
                                            'only at its exact pinned job and label')
                            if policy == 'protected_shape' and job != 'prebuilt':
                                expected.append(f'{prefix} must use a bare scalar '
                                                'protected GKE scale-set name')
                        elif policy == 'gke':
                            expected.append(
                                f'{prefix} may use GKE routing only at its exact pinned job and label')
                            if fixture_role == 'credentialed':
                                expected.append(f'{prefix} must not expose credentials on GKE')
                            if fixture_role == 'token-only':
                                expected.append(f'{prefix} must use a bare scalar GKE scale-set name')
                        findings = ci_preflight.runner_findings({**workflows, name: changed})
                        self.assertCountEqual(
                            findings, expected,
                            msg=f'{prefix}: wrong runner {wrong!r} ({policy})')

    def test_gkp_labels_no_unpinned(self):
        for event in ('workflow_dispatch', 'push', 'pull_request', 'workflow_call'):
            for label in (GKP_2, GKP_4, GKP_PREBUILT, GKP_OD_4, GKP_OD_PREBUILT,
                          GKP_BOOKWORM, GKP_ARM64):
                workflow = (f'on: {event}\njobs:\n  inspect:\n'
                            + runner_declaration(label) + '    steps:\n      - run: "true"\n')
                with self.subTest(event=event, label=label):
                    self.assertIn('unknown.yml job inspect may use protected GKE routing '
                                  'only at its exact pinned job and label',
                                  ci_preflight.runner_findings({'unknown.yml': workflow}))

    def test_gkp_jobs_keep_environment(self):
        workflows = self.workflows()
        for name, job, environment in (
                ('release.yml', 'release', 'release'),
                ('release.yml', 'notify-hub', 'release'),
                ('release-ruleset-probe.yml', 'probe', 'release'),
                ('promote-baseline.yml', 'promote', 'release-bot')):
            for replacement in ('', '    environment: other\n',
                                '    environment: ${{ inputs.environment }}\n'):
                with self.subTest(workflow=name, job=job, environment=replacement):
                    changed = in_job(workflows[name], job,
                                     f'    environment: {environment}\n', replacement)
                    self.assertIn(f'{name} job {job} must use environment {environment} '
                                  'on its protected release job',
                                  ci_preflight.runner_findings({**workflows, name: changed}))

    def test_cred_exempt_needs_exact_gkp(self):
        workflows = self.workflows(legacy_release=True)
        baseline = ci_preflight.runner_findings(workflows)
        for name, jobs in EXPECTED_GKP_JOBS.items():
            for job, label in jobs.items():
                if job == 'prebuilt':
                    continue  # The artifact matrix has no production-credential exemption.
                finding = (f'{name} job {job} must keep production credentials '
                           'on a hosted standard runner')
                self.assertNotIn(finding, baseline)
                wrong_size = GKP_4 if label == GKP_2 else GKP_2
                for runner in (GKE_2, wrong_size, f'"{label}"', f'["self-hosted","{label}"]'):
                    with self.subTest(workflow=name, job=job, runner=runner):
                        changed = in_job(workflows[name], job, runner_declaration(label),
                                         runner_declaration(runner))
                        self.assertNotEqual(changed, workflows[name])
                        self.assertIn(finding, ci_preflight.runner_findings({**workflows, name: changed}))
                renamed = workflows[name].replace(f'\n  {job}:\n', f'\n  {job}-unlisted:\n', 1)
                self.assertNotEqual(renamed, workflows[name])
                self.assertIn(f'{name} job {job}-unlisted must keep production credentials '
                              'on a hosted standard runner',
                              ci_preflight.runner_findings({**workflows, name: renamed}))
        changed = in_job(workflows['release.yml'], 'prebuilt', '    steps:\n',
                         '    env:\n      DEPLOY_TOKEN: ${{ secrets.DEPLOY_KEY }}\n    steps:\n')
        for runner in (HOSTED_MATRIX_RUNNER, GKP_PREBUILT, GKP_OD_PREBUILT):
            with self.subTest(prebuilt_runner=runner):
                literal = in_job(changed, 'prebuilt', runner_declaration(HOSTED_MATRIX_RUNNER),
                                 runner_declaration(runner))
                self.assertIn('release.yml job prebuilt must keep production credentials '
                              'on a hosted standard runner',
                              ci_preflight.runner_findings({**workflows, 'release.yml': literal}))

    def test_protected_release_jobs_refuse_containers_and_services(self):
        workflows = self.workflows(legacy_release=False)
        self.assertEqual(ci_preflight.runner_findings(workflows), [])
        for name, job in (('release.yml', 'release'), ('release.yml', 'notify-hub'),
                          ('release-ruleset-probe.yml', 'probe'),
                          ('promote-baseline.yml', 'promote')):
            for key, value, finding in (
                    ('container', 'ubuntu:24.04', 'a job container'),
                    ('services', '\n      database:\n        image: postgres:16', 'job services')):
                with self.subTest(workflow=name, job=job, key=key):
                    changed = in_job(workflows[name], job, '    steps:\n',
                                     f'    {key}: {value}\n    steps:\n')
                    self.assertNotEqual(changed, workflows[name])
                    self.assertIn(f'{name} job {job} must not declare {finding} '
                                  'on its protected release job',
                                  ci_preflight.runner_findings({**workflows, name: changed}))

    def test_release_and_notify_hub_environment_removal_is_refused_by_the_full_contract(self):
        workflows = self.workflows(legacy_release=False)
        sources = [(ROOT / path).read_text() for path in CI_SOURCES]
        named = {Path(path).name for path in CI_SOURCES}
        others = {name: text for name, text in workflows.items() if name not in named}
        self.assertEqual(ci_workflow_findings(*sources, others=others), [])
        release = others['release.yml']
        for job in ('release', 'notify-hub'):
            body = _jobs(release)[job]
            # Hosted jobs that hold the App credential keep the release environment.
            self.assertEqual(ci_preflight._job_values(body, 'runs-on', unquote=False), [HOSTED_X86])
            self.assertEqual(body.count('    environment: release\n'), 1)
            mint = (f'release.yml job {job}: App-token minting/private-key use requires a '
                    'literal, non-empty environment; review other minting methods by hand')
            for replacement, mint_refused in (
                    ('', True), ('    environment: other\n', False),
                    ('    environment: ${{ inputs.environment }}\n', True)):
                with self.subTest(job=job, environment=replacement):
                    changed = in_job(release, job, '    environment: release\n', replacement)
                    self.assertNotEqual(changed, release)
                    findings = ci_workflow_findings(
                        *sources, others={**others, 'release.yml': changed})
                    self.assertIn(f'release.yml job {job} must use environment release '
                                  'on its protected release job', findings)
                    self.assertEqual(mint in findings, mint_refused)

    def test_hosted_credentialed_jobs_need_their_exact_hosted_pin(self):
        # The probe, baseline promotion and docs deployment hold credentials and
        # now run on the hosted x86 image; any other image is refused at the pin.
        workflows = self.workflows(legacy_release=False)
        self.assertEqual(ci_preflight.runner_findings(workflows), [])
        credential_finding = 'must keep production credentials on a hosted standard runner'
        for name, job in (('release-ruleset-probe.yml', 'probe'),
                          ('promote-baseline.yml', 'promote'),
                          ('docs-post.yml', 'build'),
                          ('release.yml', 'release'),
                          ('release.yml', 'notify-hub')):
            self.assertEqual(ci_preflight._job_values(
                _jobs(workflows[name])[job], 'runs-on', unquote=False), [HOSTED_X86])
            # The probe and promotion jobs compare the runner text exactly, so a quoted
            # scalar is refused; the docs deployment pin compares the label itself and
            # YAML quoting does not change it, so that one is not a wrong value there.
            quoted = [] if name == 'docs-post.yml' else [f'"{HOSTED_X86}"']
            for wrong in (GKE_2, GKP_2, 'ubuntu-latest', 'ubuntu-22.04',
                          LEGACY_PR_RUNNER, HOSTED_ARM, *quoted):
                with self.subTest(workflow=name, job=job, runner=wrong):
                    changed = in_job(workflows[name], job, runner_declaration(HOSTED_X86),
                                     runner_declaration(wrong))
                    self.assertNotEqual(changed, workflows[name])
                    findings = ci_preflight.runner_findings({**workflows, name: changed})
                    # Breaking the hosted pair restores the legacy isolated-pin finding.
                    expected = RELEASE_RUNNER if name == 'release.yml' else HOSTED_X86
                    suffix = 'isolated release' if name == 'release.yml' else 'hosted'
                    self.assertIn(f'{name} job {job} must run on {expected} ({suffix})', findings)
                    if wrong in (GKE_2, GKP_2, 'ubuntu-latest', 'ubuntu-22.04', LEGACY_PR_RUNNER):
                        self.assertIn(f'{name} job {job} {credential_finding}', findings)

    def test_retired_vm_labels_refused(self):
        workflows = self.workflows()
        for name, workflow in workflows.items():
            for label in RETIRED_VM_LABELS:
                changed = re.sub(r'^name: .+$', f'name: {label}', workflow, count=1, flags=re.MULTILINE)
                self.assertNotEqual(changed, workflow)
                self.assertIn(f'{name} must not name retired GCP main/post runner labels',
                              ci_preflight.runner_findings({**workflows, name: changed}))

    def test_gkp_refuses_containers(self):
        workflows = self.workflows(legacy_release=True)
        for name, jobs in EXPECTED_GKP_JOBS.items():
            caller = ('on: pull_request\njobs:\n  call:\n'
                      f'    uses: ./.github/workflows/{name}\n')
            self.assertIn(f'{name} is reachable from pull_request and must not contain GKE routing',
                          ci_preflight.runner_findings({**workflows, 'caller.yml': caller}))
            for job in jobs:
                for key, value, finding in (
                        ('container', 'ubuntu:24.04', 'a job container'),
                        ('services', '\n      database:\n        image: postgres:16', 'job services')):
                    changed = in_job(workflows[name], job, '    steps:\n',
                                     f'    {key}: {value}\n    steps:\n')
                    self.assertIn(f'{name} job {job} must not declare {finding} on protected GKE',
                                  ci_preflight.runner_findings({**workflows, name: changed}))

    def test_release_eigen_exact(self):
        workflows = self.workflows(legacy_release=True)
        workflow = workflows['release.yml']
        prebuilt = _jobs(workflow)['prebuilt']
        steps = ci_preflight._steps(prebuilt)
        install_name = 'Install Eigen3 (Linux)'
        x86_name = 'Assert Eigen3 3.4.0 on the protected Linux x86_64 slice'
        arm_name = 'Assert Eigen3 3.4.0 on ARM'
        configure_name = 'Configure'
        install, x86, arm, configure = (
            ci_preflight._step_named(steps, '      - name: ' + name)
            for name in (install_name, x86_name, arm_name, configure_name))
        for name, step in ((install_name, install), (x86_name, x86),
                           (arm_name, arm), (configure_name, configure)):
            self.assertTrue(step, f'{name} must be exactly one named step')
        # Host order: every Linux leg installs, each host asserts 3.4.0, then ARM configures.
        self.assertLess(steps.index(install), steps.index(x86))
        self.assertLess(steps.index(x86), steps.index(arm))
        self.assertLess(steps.index(arm), steps.index(configure))
        # Every Linux leg installs the unversioned package; the version is asserted
        # afterwards, once per host, never inside the install step.
        install_lines = [
            '      - name: Install Eigen3 (Linux)',
            "        if: runner.os == 'Linux'",
            '        run: |',
            '          sudo apt-get update',
            '          sudo apt-get install -y libeigen3-dev']
        # The protected x86_64 slice locates the headers, then asserts 3/4/0 through them.
        x86_lines = [
            '      - name: Assert Eigen3 3.4.0 on the protected Linux x86_64 slice',
            "        if: runner.os == 'Linux' && matrix.triple == 'linux-x86_64'",
            '        run: |',
            '          set -euo pipefail',
            '          hdr=""',
            '          for p in /usr/include/eigen3/Eigen/Core /usr/local/include/eigen3/Eigen/Core; do',
            '            if [ -f "$p" ]; then hdr="$p"; break; fi',
            '          done',
            '          if [ -z "$hdr" ]; then',
            '            echo "::error::Eigen3 headers not found on the protected GKE runner"',
            '            exit 1',
            '          fi',
            '          macros="$(dirname "$hdr")/src/Core/util/Macros.h"',
            "          grep -Eq '^#define EIGEN_WORLD_VERSION[[:space:]]+3[[:space:]]*$' \"$macros\"",
            "          grep -Eq '^#define EIGEN_MAJOR_VERSION[[:space:]]+4[[:space:]]*$' \"$macros\"",
            "          grep -Eq '^#define EIGEN_MINOR_VERSION[[:space:]]+0[[:space:]]*$' \"$macros\"",
            '          echo "Eigen3 3.4.0 present at $(dirname "$(dirname "$hdr")")"']
        # The ARM leg asserts 3/4/0 separately, in the exact headers CMake will consume.
        arm_lines = [
            '      - name: Assert Eigen3 3.4.0 on ARM',
            "        if: runner.os == 'Linux' && matrix.triple == 'linux-aarch64'",
            '        run: |',
            '          set -euo pipefail',
            '          macros=/usr/include/eigen3/Eigen/src/Core/util/Macros.h',
            "          grep -Eq '^#define EIGEN_WORLD_VERSION[[:space:]]+3[[:space:]]*$' \"${macros}\"",
            "          grep -Eq '^#define EIGEN_MAJOR_VERSION[[:space:]]+4[[:space:]]*$' \"${macros}\"",
            "          grep -Eq '^#define EIGEN_MINOR_VERSION[[:space:]]+0[[:space:]]*$' \"${macros}\""]
        for step, lines in ((install, install_lines), (x86, x86_lines), (arm, arm_lines)):
            self.assertEqual(ci_preflight._code(step), lines)
        self.assertEqual(ci_preflight._code(ci_preflight.RELEASE_EIGEN_INSTALL_STEP),
                         install_lines)
        self.assertEqual(ci_preflight._code(ci_preflight.RELEASE_EIGEN_ASSERT_STEP), x86_lines)
        self.assertNotIn('libeigen3-dev=', install)
        self.assertNotIn('dpkg-query', install)
        # The ARM configure consumes exactly the system Eigen the ARM step asserted.
        for line in ("        if: matrix.triple == 'linux-aarch64'",
                     '            -DEigen3_DIR:PATH=/usr/share/eigen3/cmake \\',
                     '            -DFETCHCONTENT_FULLY_DISCONNECTED=ON \\',
                     "          grep -Fx 'Eigen3_DIR:PATH=/usr/share/eigen3/cmake' build/CMakeCache.txt"):
            self.assertIn(line, ci_preflight._code(configure))
        builder = ci_preflight._step_named(
            ci_preflight._steps(prebuilt),
            '      - name: Build x86_64 in preloaded Bookworm')
        self.assertIn('bash scripts/build_prebuilt_bookworm.sh', builder)
        eigen_finding = ('release.yml prebuilt must install Eigen and assert exactly 3.4.0 '
                         'before configuring')
        steps_finding = ('release.yml prebuilt must retain the credential-free Bookworm build, '
                         'ARM Eigen setup, all-library glibc gate and packed-archive consumer '
                         'before upload')
        self.assertEqual(ci_preflight.release_prebuilt_workflow_findings(workflow), [])
        self.assertNotIn(eigen_finding, ci_preflight.runner_findings({'release.yml': workflow}))
        # Each row alters one literal inside the named shipped step; a row whose old text
        # is the whole step removes it. The macro text now appears in both host steps, so
        # every row is applied inside its own step. Every row must break the whole-step
        # contract; a `gated` row (install, x86_64 assertion, Configure anchor) must also
        # break the named-step check that pins them before Configure.
        for name, old, new, gated in (
                # Install: every Linux leg, the index refresh and the unversioned package.
                (install_name, "if: runner.os == 'Linux'", 'if: false', True),
                (install_name, "if: runner.os == 'Linux'",
                 "if: runner.os == 'Linux' && matrix.triple == 'linux-aarch64'", True),
                (install_name, 'sudo apt-get update', 'true', True),
                (install_name, 'sudo apt-get install -y libeigen3-dev', 'true', True),
                (install_name, 'libeigen3-dev', 'libeigen3-dev=3.3.9-1', True),
                (install_name, 'libeigen3-dev', 'libeigen3-dev=3.4.0-4', True),
                (install_name, install, '', True),
                # x86_64 assertion: host guard, strict shell, header search, macros path,
                # missing-header exit and each of the three version headers.
                (x86_name, "if: runner.os == 'Linux' && matrix.triple == 'linux-x86_64'",
                 'if: false', True),
                (x86_name, " && matrix.triple == 'linux-x86_64'", '', True),
                (x86_name, 'set -euo pipefail', 'true', True),
                (x86_name, '/usr/include/eigen3/Eigen/Core', '/other/eigen/Eigen/Core', True),
                (x86_name, 'macros="$(dirname "$hdr")/src/Core/util/Macros.h"',
                 'macros=/other/eigen/Eigen/src/Core/util/Macros.h', True),
                (x86_name, 'exit 1', 'exit 0', True),
                (x86_name, 'EIGEN_WORLD_VERSION[[:space:]]+3',
                 'EIGEN_WORLD_VERSION[[:space:]]+4', True),
                (x86_name, 'EIGEN_MAJOR_VERSION[[:space:]]+4',
                 'EIGEN_MAJOR_VERSION[[:space:]]+3', True),
                (x86_name, 'EIGEN_MINOR_VERSION[[:space:]]+0',
                 'EIGEN_MINOR_VERSION[[:space:]]+1', True),
                (x86_name, x86_name, 'Assert Eigen3 3.4.0 on Linux x86_64', True),
                (x86_name, x86, '', True),
                # ARM assertion: host guard, strict shell, macros path and the same three
                # version headers, mutated in the ARM step only.
                (arm_name, "if: runner.os == 'Linux' && matrix.triple == 'linux-aarch64'",
                 'if: false', False),
                (arm_name, " && matrix.triple == 'linux-aarch64'", '', False),
                (arm_name, "matrix.triple == 'linux-aarch64'",
                 "matrix.triple == 'linux-x86_64'", False),
                (arm_name, 'set -euo pipefail', 'true', False),
                (arm_name, 'macros=/usr/include/eigen3/Eigen/src/Core/util/Macros.h',
                 'macros=/other/eigen/Eigen/src/Core/util/Macros.h', False),
                (arm_name, 'EIGEN_WORLD_VERSION[[:space:]]+3',
                 'EIGEN_WORLD_VERSION[[:space:]]+4', False),
                (arm_name, 'EIGEN_MAJOR_VERSION[[:space:]]+4',
                 'EIGEN_MAJOR_VERSION[[:space:]]+3', False),
                (arm_name, 'EIGEN_MINOR_VERSION[[:space:]]+0',
                 'EIGEN_MINOR_VERSION[[:space:]]+1', False),
                (arm_name, arm_name, 'Assert Eigen3 3.4.0 on arm64', False),
                (arm_name, arm, '', False),
                # Configure: the Eigen directory, the cache proof and offline FetchContent.
                (configure_name, '-DEigen3_DIR:PATH=/usr/share/eigen3/cmake',
                 '-DEigen3_DIR:PATH=/other/eigen', False),
                (configure_name, '-DEigen3_DIR:PATH=/usr/share/eigen3/cmake',
                 '-DEigen3_DIR=/usr/share/eigen3/cmake', False),
                (configure_name,
                 "grep -Fx 'Eigen3_DIR:PATH=/usr/share/eigen3/cmake' build/CMakeCache.txt",
                 'true', False),
                (configure_name, '-DFETCHCONTENT_FULLY_DISCONNECTED=ON',
                 '-DFETCHCONTENT_FULLY_DISCONNECTED=OFF', False),
                (configure_name, configure_name, 'Configure ARM', True)):
            with self.subTest(step=name, old=old.splitlines()[0].strip(), new=new):
                changed = in_step(workflow, 'prebuilt', name, old, new)
                self.assertNotEqual(changed, workflow)
                self.assertIn(steps_finding,
                              ci_preflight.release_prebuilt_workflow_findings(changed))
                if gated:
                    self.assertIn(eigen_finding,
                                  ci_preflight.runner_findings({'release.yml': changed}))
        # Reordered copies keep every step and move one pair across the other: the
        # assertion before its install, and Configure before either host assertion.
        shipped_order = [ci_preflight._code(step)[0] for step in steps]
        for label, changed, gated in (
                ('x86_64 assertion before the install',
                 workflow.replace(install + '\n' + x86, x86 + '\n' + install, 1), True),
                ('Configure before the x86_64 assertion',
                 workflow.replace(arm + '\n' + configure, arm, 1)
                 .replace(x86, configure + '\n' + x86, 1), True),
                ('Configure before the ARM assertion',
                 workflow.replace(arm + '\n' + configure, configure + '\n' + arm, 1), False)):
            with self.subTest(order=label):
                order = [ci_preflight._code(step)[0]
                         for step in ci_preflight._steps(_jobs(changed)['prebuilt'])]
                self.assertNotEqual(order, shipped_order)
                self.assertEqual(sorted(order), sorted(shipped_order))
                self.assertIn(steps_finding,
                              ci_preflight.release_prebuilt_workflow_findings(changed))
                if gated:
                    self.assertIn(eigen_finding,
                                  ci_preflight.runner_findings({'release.yml': changed}))


class PrebuiltCredentialAdmission(unittest.TestCase):
    """Exercise the token-only prebuilt credential surface."""

    DEPLOYMENT_ENVIRONMENT = '    environment: release\n'
    CREDENTIAL_FINDING = ('release.yml job prebuilt must keep production credentials '
                          'on a hosted standard runner')
    NEEDS_FINDING = 'release.yml prebuilt must retain needs: release before build'
    WORKFLOW_PERMISSIONS_FINDING = (
        'release.yml prebuilt must retain workflow permissions: contents: write')
    JOB_PERMISSIONS_FINDING = (
        'release.yml prebuilt must retain job permissions: contents: write')
    USES_FINDING = 'release.yml prebuilt must not use a reusable workflow'
    EVENT_FINDING = 'release.yml must retain workflow_dispatch only for protected release jobs'
    UNPARSED_FINDING = 'release.yml has jobs lines the runner contract cannot read'
    PROTECTED_ROUTING_FINDING = (
        'release.yml job prebuilt may use protected GKE routing '
        'only at its exact pinned job and label')
    PREBUILT_RUNNER_FINDING = (
        'release.yml job prebuilt must run on ${{ matrix.runner }} (isolated release)')
    CONTAINER_FINDING = (
        'release.yml job prebuilt must not declare a job container on protected GKE')
    SERVICES_FINDING = (
        'release.yml job prebuilt must not declare job services on protected GKE')
    INPUT_FINDING = ('release.yml prebuilt must not override toolchain, Docker or '
                     'shared-path inputs')

    def setUp(self):
        self.workflows = {path.name: path.read_text()
                          for path in (ROOT / '.github/workflows').glob('*.yml')}
        # These methods retain the prior matrix admission target; OptionCAdmission
        # below reads the actual split workflow separately.
        self.shipped = hosted_matrix_release_workflow(self.workflows['release.yml'])
        self.release = legacy_release_workflow(self.shipped)

    def findings(self, workflow, *, name='release.yml'):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / name
            path.write_text(workflow)
            workflows = {**self.workflows, name: path.read_text()}
            return ci_preflight.runner_findings(workflows)

    def test_shipped_prebuilt_is_token_only_without_deployment_environment(self):
        body = _jobs(self.shipped)['prebuilt']
        self.assertEqual(ci_preflight._job_values(body, 'environment'), [])
        self.assertIsNone(ci_preflight.GKP_JOB_ENVIRONMENTS['release.yml'].get('prebuilt'))
        self.assertEqual(self.findings(self.shipped), [])

    def test_shipped_inherited_release_tag_binding_is_not_a_shell_env_override(self):
        self.assertEqual(ci_preflight._job_block(self.shipped, 'env'),
                         ['env:', '  PINEFORGE_REQUIRE_RELEASE_TAGS: "1"'])
        self.assertEqual(ci_preflight.release_prebuilt_workflow_findings(self.shipped), [])
        self.assertEqual(self.findings(self.shipped), [])

    def test_inherited_shell_docker_toolchain_and_shared_path_bindings_are_refused(self):
        for name in ('BASH_ENV', 'ENV', 'eNv', 'PATH', 'DOCKER_HOST', 'DOCKER_CONFIG',
                     'CMAKE_TOOLCHAIN_FILE', 'CC', 'CXX', 'CFLAGS', 'CXXFLAGS', 'LDFLAGS',
                     'GITHUB_ENV', 'GITHUB_WORKSPACE', 'GITHUB_OUTPUT', 'GITHUB_UNLISTED',
                     'RUNNER_TEMP', 'RUNNER_UNLISTED', 'STAGE_DIR', 'SOURCE_SHA', 'TRIPLE',
                     'ENGINE_TOOLCHAIN_IMAGE'):
            for quote in ('', '"', "'"):
                for scope in ('workflow', 'job'):
                    with self.subTest(name=name, quote=quote, scope=scope):
                        binding = f'{quote}{name}{quote}: /outside/input\n'
                        if scope == 'workflow':
                            changed = self.shipped.replace('env:\n', 'env:\n  ' + binding, 1)
                        else:
                            changed = in_job(
                                self.shipped, 'prebuilt', '    steps:\n',
                                '    env:\n      ' + binding + '    steps:\n')
                        self.assertNotEqual(changed, self.shipped)
                        self.assertIn(self.INPUT_FINDING,
                                      ci_preflight.release_prebuilt_workflow_findings(changed))

    def test_duplicate_flow_and_expression_inherited_environments_fail_closed(self):
        original = 'env:\n  PINEFORGE_REQUIRE_RELEASE_TAGS: "1"\n'
        self.assertEqual(self.shipped.count(original), 1)
        for value in ('env: {BASH_ENV: /outside/input}\n',
                      'env: ${{ inputs.environment }}\n',
                      original + 'env:\n  ENV: /outside/input\n'):
            with self.subTest(scope='workflow', value=value):
                changed = self.shipped.replace(original, value, 1)
                self.assertNotEqual(changed, self.shipped)
                self.assertIn(self.INPUT_FINDING,
                              ci_preflight.release_prebuilt_workflow_findings(changed))
        for value in ('    env: {DOCKER_HOST: "tcp://outside:2375"}\n',
                      '    env: ${{ inputs.environment }}\n',
                      '    env:\n      TOKEN: ${{ github.token }}\n'
                      '    env:\n      ENV: /outside/input\n'):
            with self.subTest(scope='job', value=value):
                changed = in_job(self.shipped, 'prebuilt', '    steps:\n',
                                 value + '    steps:\n')
                self.assertIn(self.INPUT_FINDING,
                              ci_preflight.release_prebuilt_workflow_findings(changed))

    def test_only_github_token_without_deployment_environment_is_admitted(self):
        self.assertIn('${{ secrets.GITHUB_TOKEN }}', _jobs(self.release)['prebuilt'])
        self.assertEqual(ci_preflight._job_values(_jobs(self.release)['prebuilt'],
                                                 'environment'), [])
        self.assertEqual(self.findings(self.release), [])
        for reference in ('secrets.GITHUB_TOKEN', "secrets['GITHUB_TOKEN']",
                          'secrets["GITHUB_TOKEN"]', 'github.token'):
            with self.subTest(reference=reference):
                changed = in_job(self.release, 'prebuilt', '    steps:\n',
                                 '    env:\n      TOKEN: ${{ ' + reference + ' }}\n'
                                 '    steps:\n')
                self.assertNotEqual(changed, self.release)
                self.assertEqual(self.findings(changed), [])

    def with_run_content(self, content):
        anchor = ('      - name: Bundle docs into tarball root\n'
                  '        run: |\n'
                  '          set -euo pipefail\n')
        self.assertEqual(_jobs(self.release)['prebuilt'].count(anchor), 1)
        changed = in_job(self.release, 'prebuilt', anchor,
                         anchor + '          ' + content + '\n')
        self.assertIn('          ' + content + '\n', _jobs(changed)['prebuilt'])
        return changed

    def with_trailing_workflow_env(self, binding):
        original = 'env:\n  PINEFORGE_REQUIRE_RELEASE_TAGS: "1"\n'
        self.assertEqual(self.release.count(original), 1)
        changed = self.release.replace(original, '', 1).rstrip('\n')
        changed += '\n\n' + original + binding
        self.assertGreater(changed.index('\nenv:\n'), changed.index('\njobs:\n'))
        self.assertEqual(_jobs(changed)['prebuilt'], _jobs(self.release)['prebuilt'])
        return changed

    def assert_secret_refused(self, changed):
        self.assertNotEqual(changed, self.release)
        self.assertEqual(ci_preflight._job_values(_jobs(changed)['prebuilt'],
                                                 'environment'), [])
        self.assertIn(self.CREDENTIAL_FINDING, self.findings(changed))

    def assert_prebuilt_admission_refused(self, changed, finding):
        self.assertNotEqual(changed, self.release)
        findings = self.findings(changed)
        self.assertIn(finding, findings)
        self.assertNotIn(self.CREDENTIAL_FINDING, findings)

    def test_hash_led_run_block_secret_is_refused(self):
        changed = self.with_run_content('# ${{ secrets.DEPLOY_TOKEN }}')
        self.assert_secret_refused(changed)

    def test_inline_run_block_secret_is_refused(self):
        changed = self.with_run_content(': # ${{ secrets.DEPLOY_TOKEN }}')
        self.assert_secret_refused(changed)

    def test_bracket_run_comment_secrets_are_refused(self):
        for reference in ("secrets['DEPLOY_TOKEN']", 'secrets["DEPLOY_TOKEN"]',
                          "secrets [ 'DEPLOY_TOKEN' ]"):
            for prefix in ('# ', '#', ': # ', ': #'):
                with self.subTest(reference=reference, prefix=prefix):
                    changed = self.with_run_content(prefix + '${{ ' + reference + ' }}')
                    self.assert_secret_refused(changed)

    def test_workflow_env_after_jobs_secrets_are_refused(self):
        for binding in (
                '  TOKEN: ${{ secrets.DEPLOY_TOKEN }}\n',
                '  TOKEN: "${{ secrets[\'DEPLOY_TOKEN\'] }}"\n',
                '  TOKEN: "prefix # ${{ secrets.DEPLOY_TOKEN }}"\n',
                '  TOKEN: |\n    # ${{ secrets["DEPLOY_TOKEN"] }}\n'):
            with self.subTest(binding=binding):
                self.assert_secret_refused(
                    self.with_trailing_workflow_env(binding))

    def test_raw_header_and_quoted_hash_secrets_are_refused(self):
        for replacement in (
                'name: Release\n# ${{ secrets.DEPLOY_TOKEN }}\n',
                'name: Release\n#${{ secrets["DEPLOY_TOKEN"] }}\n',
                'name: Release # ${{ secrets[\'DEPLOY_TOKEN\'] }}\n'):
            with self.subTest(header=replacement):
                self.assertEqual(self.release.count('name: Release\n'), 1)
                changed = self.release.replace('name: Release\n', replacement, 1)
                self.assert_secret_refused(changed)
        changed = in_job(
            self.release, 'prebuilt', '    steps:\n',
            '    env:\n      TOKEN: "prefix # ${{ secrets.DEPLOY_TOKEN }}"\n'
            '    steps:\n')
        self.assert_secret_refused(changed)

    def test_comment_whole_dynamic_and_lookalike_secret_contexts_are_refused(self):
        for reference in (
                'secrets', 'toJSON(secrets)', 'secrets[inputs.secret_name]',
                "secrets[format('{0}', 'DEPLOY_TOKEN')]",
                'secrets.GITHUB_TOKEN_SUFFIX', "secrets['GITHUB_TOKEN_SUFFIX']",
                "format('}}{0}', toJSON(secrets))",
                "format('it''s }}{0}', toJSON(secrets))"):
            with self.subTest(reference=reference):
                changed = self.with_run_content('# ${{ ' + reference + ' }}')
                self.assert_secret_refused(changed)

    def test_github_token_raw_comments_and_trailing_workflow_env_are_admitted(self):
        self.assertEqual(self.findings(self.release), [])
        for reference in ('secrets.GITHUB_TOKEN', "secrets['GITHUB_TOKEN']",
                          'secrets["GITHUB_TOKEN"]', 'github.token'):
            for prefix in ('# ', '#'):
                with self.subTest(reference=reference, prefix=prefix):
                    changed = self.with_run_content(prefix + '${{ ' + reference + ' }}')
                    self.assertNotEqual(changed, self.release)
                    self.assertEqual(self.findings(changed), [])
            with self.subTest(reference=reference, scope='trailing workflow env'):
                changed = self.with_trailing_workflow_env(
                    '  TOKEN: "prefix # ${{ ' + reference + ' }}"\n')
                self.assertNotEqual(changed, self.release)
                self.assertEqual(self.findings(changed), [])
        prose = self.with_run_content('# The secrets context is evaluated before the shell.')
        self.assertEqual(self.findings(prose), [])
        for documentation in (
                '# secrets PINEFORGE_APP_ID + PINEFORGE_APP_PRIVATE_KEY\n',
                '# private-key inputs are documented here, not supplied.\n',
                'run-name: "Document private-key inputs # without supplying them"\n'):
            with self.subTest(documentation=documentation):
                changed = documentation + self.release
                self.assertNotEqual(changed, self.release)
                self.assertEqual(self.findings(changed), [])
        prose = self.with_run_content('# PINEFORGE_APP_PRIVATE_KEY is documentation.')
        self.assertNotEqual(prose, self.release)
        self.assertEqual(self.findings(prose), [])
        prose = self.with_run_content('# python3 mint.py --private-key example.pem')
        self.assertNotEqual(prose, self.release)
        self.assertEqual(self.findings(prose), [])

    def test_other_jobs_app_credentials_do_not_enter_the_prebuilt_scan(self):
        self.assertEqual(self.findings(self.release), [])
        for job in ('release', 'notify-hub'):
            with self.subTest(job=job):
                body = _jobs(self.release)[job]
                self.assertIn('uses: actions/create-github-app-token@', body)
                self.assertIn('private-key: ${{ secrets.', body)
                changed = in_job(
                    self.release, job, '    steps:\n',
                    '    env:\n      EXTRA_TOKEN: ${{ secrets.OTHER_TOKEN }}\n'
                    '    steps:\n')
                self.assertNotEqual(changed, self.release)
                self.assertEqual(_jobs(changed)['prebuilt'], _jobs(self.release)['prebuilt'])
                self.assertEqual(self.findings(changed), [])

    def test_prebuilt_admission_requires_release_needs(self):
        for replacement in ('', '    needs: other\n',
                            '    needs: [release, notify-hub]\n',
                            '    needs: ${{ inputs.needs }}\n',
                            '    needs: release\n' * 2):
            with self.subTest(needs=replacement):
                changed = in_job(self.release, 'prebuilt', '    needs: release\n',
                                 replacement)
                self.assert_prebuilt_admission_refused(changed, self.NEEDS_FINDING)

    def test_prebuilt_admission_refuses_duplicate_strategy_keys(self):
        block = '\n'.join(ci_preflight._job_block(
            _jobs(self.release)['prebuilt'], 'strategy')) + '\n'
        self.assertEqual(_jobs(self.release)['prebuilt'].count(block), 1)
        changed = in_job(self.release, 'prebuilt', block, block * 2)
        self.assertEqual(len(ci_preflight._job_values(
            _jobs(changed)['prebuilt'], 'strategy')), 2)
        self.assert_prebuilt_admission_refused(changed, RELEASE_MATRIX_FINDING)

    def test_prebuilt_admission_refuses_missing_strategy_key(self):
        block = '\n'.join(ci_preflight._job_block(
            _jobs(self.release)['prebuilt'], 'strategy')) + '\n'
        self.assertEqual(_jobs(self.release)['prebuilt'].count(block), 1)
        changed = in_job(self.release, 'prebuilt', block, '')
        self.assertEqual(ci_preflight._job_values(_jobs(changed)['prebuilt'], 'strategy'), [])
        self.assert_prebuilt_admission_refused(changed, RELEASE_MATRIX_FINDING)

    def test_prebuilt_admission_refuses_job_level_uses(self):
        changed = in_job(
            self.release, 'prebuilt', '    steps:\n',
            '    uses: ./.github/workflows/reusable.yml\n    steps:\n')
        self.assert_prebuilt_admission_refused(changed, self.USES_FINDING)

    def test_prebuilt_admission_refuses_unparsed_job_mappings(self):
        self.assertEqual(self.release.count('\njobs:\n'), 1)
        changed = self.release.replace(
            '\njobs:\n', '\njobs:\n  "unparsed-job":\n'
            '    runs-on: ubuntu-24.04\n    steps: []\n', 1)
        self.assertTrue(ci_preflight._unparsed(changed))
        self.assert_prebuilt_admission_refused(changed, self.UNPARSED_FINDING)

    def test_prebuilt_admission_refuses_direct_event_additions(self):
        self.assertEqual(self.release.count('\non:\n'), 1)
        for event in ('push', 'pull_request', 'workflow_call'):
            with self.subTest(event=event):
                changed = self.release.replace('\non:\n', '\non:\n  ' + event + ':\n', 1)
                self.assertEqual(ci_preflight._events(changed),
                                 {'workflow_dispatch', event})
                self.assert_prebuilt_admission_refused(changed, self.EVENT_FINDING)

    def test_prebuilt_admission_requires_exact_token_permissions(self):
        for scope in ('workflow', 'job'):
            for replacement in ('', 'permissions: read-all\n',
                                'permissions:\n  contents: read\n',
                                'permissions:\n  contents: write\n  actions: write\n'):
                with self.subTest(scope=scope, permissions=replacement):
                    if scope == 'workflow':
                        changed = self.release.replace(
                            'permissions:\n  contents: write\n', replacement, 1)
                    else:
                        indented = ''.join('    ' + line + '\n'
                                           for line in replacement.splitlines())
                        changed = in_job(
                            self.release, 'prebuilt',
                            '    permissions:\n      contents: write   # gh release upload\n',
                            indented)
                    finding = (self.WORKFLOW_PERMISSIONS_FINDING if scope == 'workflow'
                               else self.JOB_PERMISSIONS_FINDING)
                    self.assert_prebuilt_admission_refused(changed, finding)

    def test_added_deployment_environments_are_refused(self):
        for replacement in (
                self.DEPLOYMENT_ENVIRONMENT, '    environment: other\n',
                '    environment:\n',
                '    environment: ""\n', "    environment: ''\n",
                '    environment: "   "\n', '    environment: null\n',
                '    environment: ${{ inputs.environment }}\n',
                '    environment: ${{ \'release\' }}\n',
                '    environment: [release]\n',
                '    environment:\n      name: release\n',
                self.DEPLOYMENT_ENVIRONMENT * 2,
                self.DEPLOYMENT_ENVIRONMENT + '    environment: other\n'):
            with self.subTest(environment=replacement):
                changed = in_job(
                    self.release, 'prebuilt', '    needs: release\n',
                    '    needs: release\n' + replacement)
                self.assertNotEqual(changed, self.release)
                self.assertIn(self.CREDENTIAL_FINDING, self.findings(changed))
        step_only = self.release
        step_only = in_job(step_only, 'prebuilt', '    steps:\n',
                           '    steps:\n      - run: "true"\n'
                           '        environment: release\n')
        self.assertIn(
            'release.yml prebuilt must retain the credential-free Bookworm build, '
            'ARM Eigen setup, all-library glibc gate and packed-archive consumer '
            'before upload',
            self.findings(step_only))

    def test_prebuilt_keeps_production_secret_rejections(self):
        for reference in ('secrets.DEPLOY_KEY', "secrets['DEPLOY_KEY']",
                          'secrets[inputs.secret_name]', 'secrets . DEPLOY_KEY',
                          'toJSON(secrets)', 'secrets'):
            for location in ('job', 'step', 'workflow'):
                with self.subTest(reference=reference, location=location):
                    value = '${{ ' + reference + ' }}'
                    if location == 'workflow':
                        changed = self.release.replace(
                            'env:\n', 'env:\n  DEPLOY_TOKEN: ' + value + '\n', 1)
                    else:
                        insertion = ('    env:\n      DEPLOY_TOKEN: ' + value + '\n'
                                     '    steps:\n' if location == 'job' else
                                     '    steps:\n      - run: "true"\n'
                                     '        env:\n          DEPLOY_TOKEN: ' + value + '\n')
                        changed = in_job(self.release, 'prebuilt', '    steps:\n', insertion)
                    self.assertNotEqual(changed, self.release)
                    self.assertIn(self.CREDENTIAL_FINDING, self.findings(changed))
        for secrets in ('inherit', '${{ inputs.secrets }}',
                        '\n      DEPLOY_TOKEN: ${{ secrets.DEPLOY_KEY }}'):
            with self.subTest(secrets=secrets):
                changed = in_job(self.release, 'prebuilt', '    steps:\n',
                                 '    secrets: ' + secrets + '\n    steps:\n')
                self.assertIn(self.CREDENTIAL_FINDING, self.findings(changed))

    def test_prebuilt_keeps_app_mint_and_private_key_rejections(self):
        for step in (
                '      - uses: actions/create-github-app-token@' + ActionPins.SHA
                + ' # v2.0.0\n',
                '      - uses: tibdex/github-app-token@' + ActionPins.SHA + ' # v2.0.0\n',
                '      - uses: example/token@' + ActionPins.SHA + ' # v1.0.0\n'
                '        with:\n          private-key: ${{ github.token }}\n',
                '      - uses: example/token@' + ActionPins.SHA + ' # v1.0.0\n'
                '        with:\n          private_key: ${{ secrets.RELEASE_PEM }}\n',
                '      - uses: example/token@' + ActionPins.SHA + ' # v1.0.0\n'
                '        with:\n          "private-key": ${{ github.token }}\n',
                '      - run: python3 mint.py\n'
                '        env:\n          APP_PRIVATE_KEY: literal-key-input\n',
                '      - run: python3 mint.py\n'
                '        env:\n          APP_KEY: |\n'
                '            -----BEGIN RSA PRIVATE KEY-----\n'
                '            key-material\n'
                '            -----END RSA PRIVATE KEY-----\n',
                '      - run: python3 mint.py --private-key example.pem\n',
                '      - run: gh api --method POST app/installations/123/access_tokens\n',
                '      - run: node -e "createAppAuth({appId, privateKey})"\n'):
            with self.subTest(step=step):
                changed = in_job(self.release, 'prebuilt', '    steps:\n',
                                 '    steps:\n' + step)
                self.assertIn(self.CREDENTIAL_FINDING, self.findings(changed))

    def test_prebuilt_keeps_job_and_workflow_oidc_rejections(self):
        for permissions in ('write-all',
                            '\n      contents: write\n      id-token: write'):
            with self.subTest(permissions=permissions):
                changed = in_job(
                    self.release, 'prebuilt',
                    '    permissions:\n      contents: write   # gh release upload\n',
                    '    permissions: ' + permissions + '\n')
                self.assertIn(self.CREDENTIAL_FINDING, self.findings(changed))
        inherited = self.release.replace(
            'permissions:\n  contents: write\n',
            'permissions:\n  contents: write\n  id-token: write\n', 1)
        self.assertNotEqual(inherited, self.release)
        self.assertIn(self.CREDENTIAL_FINDING, self.findings(inherited))

    def test_prebuilt_admission_requires_the_exact_job_matrix_and_runners(self):
        for before, after, finding in (
                ('    runs-on: ${{ matrix.runner }}\n', runner_declaration(GKP_OD_PREBUILT),
                 self.PREBUILT_RUNNER_FINDING),
                ('    runs-on: ${{ matrix.runner }}\n', runner_declaration(GKP_PREBUILT),
                 self.PREBUILT_RUNNER_FINDING),
                ('    runs-on: ${{ matrix.runner }}\n', '    runs-on: ${{ inputs.runner }}\n',
                 self.PREBUILT_RUNNER_FINDING),
                ('    runs-on: ${{ matrix.runner }}\n',
                 '    runs-on: ${{ matrix.runner }}\n' * 2,
                 self.PREBUILT_RUNNER_FINDING),
                (f'            runner: {GKP_OD_PREBUILT}\n',
                 '            runner: gkp-od-8cpu-16gb-amd64\n',
                 RELEASE_MATRIX_FINDING),
                (f'            runner: {GKP_OD_PREBUILT}\n',
                 '            runner: gkp-od-16cpu-32gb-arm64-128gb\n',
                 RELEASE_MATRIX_FINDING),
                ('            runner: ubuntu-22.04-arm\n',
                 '            runner: ubuntu-24.04-arm\n',
                 RELEASE_MATRIX_FINDING),
                (f'            runner: {GKP_OD_PREBUILT}\n',
                 f'            runner: {GKP_BOOKWORM}\n',
                 RELEASE_MATRIX_FINDING),
                ('            runner: ubuntu-22.04-arm\n',
                 f'            runner: {GKP_ARM64}\n',
                 RELEASE_MATRIX_FINDING),
                ('          - triple: linux-x86_64\n', '          - triple: linux-other\n',
                 RELEASE_MATRIX_FINDING),
                ('      fail-fast: false\n', '      fail-fast: true\n',
                 RELEASE_MATRIX_FINDING),
                ('    steps:\n', '    container: ubuntu:24.04\n    steps:\n',
                 self.CONTAINER_FINDING),
                ('    steps:\n', '    services:\n      db:\n        image: postgres:16\n'
                 '    steps:\n', self.SERVICES_FINDING)):
            with self.subTest(before=before, after=after):
                changed = in_job(self.release, 'prebuilt', before, after)
                self.assertNotEqual(changed, self.release)
                self.assert_prebuilt_admission_refused(changed, finding)
        renamed = self.release.replace('\n  prebuilt:\n', '\n  prebuilt-unlisted:\n', 1)
        self.assertNotEqual(renamed, self.release)
        renamed_findings = self.findings(renamed)
        self.assertIn(self.PROTECTED_ROUTING_FINDING.replace(
            'job prebuilt ', 'job prebuilt-unlisted '), renamed_findings)
        self.assertNotIn(self.CREDENTIAL_FINDING, renamed_findings)
        unlisted_findings = self.findings(self.release, name='unlisted.yml')
        self.assertIn(self.PROTECTED_ROUTING_FINDING.replace(
            'release.yml ', 'unlisted.yml '), unlisted_findings)
        self.assertNotIn(self.CREDENTIAL_FINDING.replace('release.yml ', 'unlisted.yml '),
                         unlisted_findings)
        caller = ('on: pull_request\njobs:\n  call:\n'
                  '    uses: ./.github/workflows/release.yml\n')
        caller_findings = ci_preflight.runner_findings(
            {**self.workflows, 'release.yml': self.release, 'caller.yml': caller})
        self.assertIn('release.yml must not admit untrusted caller events '
                      'to isolated release jobs', caller_findings)
        self.assertNotIn(self.CREDENTIAL_FINDING, caller_findings)

    def test_workflow_contract_consumes_prebuilt_environment_mutations(self):
        sources = [(ROOT / path).read_text() for path in CI_SOURCES]
        named = {Path(path).name for path in CI_SOURCES}
        others = {name: text for name, text in self.workflows.items() if name not in named}
        self.assertEqual(ci_workflow_findings(
            *sources, others={**others, 'release.yml': self.release}), [])
        for replacement in (self.DEPLOYMENT_ENVIRONMENT, '    environment: other\n',
                            self.DEPLOYMENT_ENVIRONMENT * 2):
            with self.subTest(environment=replacement), tempfile.TemporaryDirectory() as directory:
                path = Path(directory) / 'release.yml'
                changed = in_job(
                    self.release, 'prebuilt', '    needs: release\n',
                    '    needs: release\n' + replacement)
                self.assertNotEqual(changed, self.release)
                path.write_text(changed)
                findings = ci_workflow_findings(
                    *sources, others={**others, 'release.yml': path.read_text()})
                self.assertIn(self.CREDENTIAL_FINDING, findings)


class OptionCAdmission(unittest.TestCase):
    """Mutation controls for the actual hosted/private-image workflow."""

    def setUp(self):
        self.workflow = (ROOT / '.github/workflows/release.yml').read_text()

    def findings(self, workflow):
        sources = [(ROOT / path).read_text() for path in CI_SOURCES]
        named = {Path(path).name for path in CI_SOURCES}
        others = {path.name: path.read_text()
                  for path in (ROOT / '.github/workflows').glob('*.yml')
                  if path.name not in named}
        return ci_workflow_findings(*sources, others={**others, 'release.yml': workflow})

    def assert_mutation(self, job, before, after):
        body = _jobs(self.workflow)[job]
        self.assertIn(before, body)
        changed = in_job(self.workflow, job, before, after)
        self.assertNotEqual(changed, self.workflow)
        step = next((step for step in ci_preflight._steps(body) if before in step), None)
        if step is None:
            finding = (f'release.yml {job} must retain its reviewed header, permissions, '
                       'dependencies and outputs')
        elif step.rstrip('\n') in [
                item.rstrip('\n') for item in ci_preflight._steps(_jobs(changed)[job])]:
            finding = f'release.yml {job} must retain exactly its reviewed ordered steps'
        else:
            name, = ci_preflight._step_values(step, 'name')
            finding = (f'release.yml {job} must retain step {name} '
                       'with its reviewed command and context')
        self.assert_refusal(changed, finding)

    def assert_refusal(self, changed, finding):
        self.assertNotEqual(changed, self.workflow)
        self.assertIn(finding, ci_preflight.release_prebuilt_workflow_findings(changed))
        # Compatibility API coverage uses the same validator, not independent evidence.
        self.assertIn(finding, ci_preflight.release_option_c_workflow_findings(changed))
        self.assertIn(finding, self.findings(changed))

    def test_actual_option_c_and_both_prior_release_forms_are_admitted(self):
        self.assertEqual(self.findings(self.workflow), [])
        self.assertEqual(ci_preflight.release_prebuilt_workflow_findings(self.workflow), [])
        self.assertEqual(ci_preflight.release_option_c_workflow_findings(self.workflow), [])
        for job, expected in ci_preflight.RELEASE_OPTION_C_JOBS.items():
            with self.subTest(template=job):
                actual = _jobs(self.workflow)[job]
                if ci_preflight._release_has_counted(actual):
                    expected = ci_preflight._release_with_counted(expected)
                self.assertEqual(ci_preflight._code(actual), ci_preflight._code(expected))
                self.assertEqual(
                    [step.rstrip('\n') for step in ci_preflight._steps(actual)],
                    [step.rstrip('\n') for step in ci_preflight._steps(expected)])
        matrix = hosted_matrix_release_workflow(self.workflow)
        self.assertEqual(self.findings(matrix), [])
        self.assertEqual(self.findings(legacy_release_workflow(matrix)), [])
        hybrid = self.workflow
        for job in ('release', 'notify-hub'):
            hybrid = in_job(hybrid, job, '    runs-on: ubuntu-24.04\n',
                            f'    runs-on: {RELEASE_RUNNER}\n')
        self.assert_refusal(
            hybrid, 'release.yml release must retain its reviewed header, permissions, '
            'dependencies and outputs')

    def test_option_c_image_pin_requires_the_new_origin_and_canonical_manifest(self):
        expected = ('us-central1-docker.pkg.dev/gen-lang-client-0864094636/'
                    'engine-release-toolchains/engine-toolchain-bookworm@sha256:'
                    '72fb3f2a4d3409e6050b17530585992784a21a4955b368cb8f8b392981abc780\n')
        actual = (ROOT / '.github/engine-toolchain-image.txt').read_bytes().decode('utf-8')
        self.assertEqual(actual, expected)
        self.assertEqual(ci_preflight.release_prebuilt_image_findings(actual), [])
        for changed in (
                '',
                expected.replace('engine-release-toolchains', 'gke-runner-images'),
                expected.replace('engine-release-toolchains', 'other-toolchains'),
                expected.replace('gen-lang-client-0864094636', 'other-project'),
                expected.replace('us-central1-docker.pkg.dev', 'other.pkg.dev'),
                expected.replace('engine-toolchain-bookworm', 'other-toolchain'),
                expected.replace(expected.split('@sha256:')[1].strip(), '0' * 64),
                expected.split('@sha256:')[0] + '\n',
                expected.split('@sha256:')[0] + '@sha256:\n',
                expected.split('@sha256:')[0] + ':latest\n',
                expected.rstrip('\n'),
                expected + '\n',
                expected.replace('\n', '\r\n'),
                ' ' + expected):
            with self.subTest(source=changed):
                self.assertNotEqual(changed, actual)
                self.assertTrue(ci_preflight.release_prebuilt_image_findings(changed))

    def test_option_c_all_three_image_reads_require_the_new_origin_guard(self):
        self.assertEqual(self.findings(self.workflow), [])
        x86 = _jobs(self.workflow)['prebuilt-x86']
        read = '          IFS= read -r ENGINE_TOOLCHAIN_IMAGE < .github/engine-toolchain-image.txt\n'
        guard = (r'          [[ "${ENGINE_TOOLCHAIN_IMAGE}" =~ ^us-central1-docker\.pkg\.dev/'
                 r'gen-lang-client-0864094636/engine-release-toolchains/'
                 r'engine-toolchain-bookworm@sha256:[0-9a-f]{64}$ ]]' + '\n')
        self.assertEqual(x86.count(read), 3)
        self.assertEqual(x86.count(guard), 3)
        for name in ('Pull the private pinned toolchain and record observations',
                     'Build x86_64 in pinned Bookworm', 'Consume packed x86_64 archive'):
            step = ci_preflight._step_named(ci_preflight._steps(x86), '      - name: ' + name)
            self.assertIn(read + guard, step)
            for changed_guard in (
                    '',
                    guard.replace('engine-release-toolchains', 'gke-runner-images'),
                    guard.replace('engine-release-toolchains', 'other-toolchains'),
                    guard.replace('us-central1-docker\\.pkg\\.dev/'
                                  'gen-lang-client-0864094636/engine-release-toolchains/', ''),
                    guard.replace('@sha256:[0-9a-f]{64}', '.*')):
                with self.subTest(step=name, guard=changed_guard):
                    changed = self.workflow.replace(step, step.replace(guard, changed_guard, 1), 1)
                    self.assert_refusal(
                        changed, f'release.yml prebuilt-x86 must retain step {name} '
                        'with its reviewed command and context')

    def test_option_c_auth_caller_permissions_and_token_custody_mutations_refuse(self):
        self.assertEqual(self.findings(self.workflow), [])
        x86 = _jobs(self.workflow)['prebuilt-x86']
        auths = [step for step in ci_preflight._steps(x86)
                 if any(action.startswith('google-github-actions/auth@')
                        for action in ci_preflight._step_values(step, 'uses'))]
        self.assertEqual(len(auths), 1)
        auth = auths[0]
        # Independently pin the confirmed OIDC contract. Read the actual
        # candidate and bind them independently of the preflight contract.
        inputs = '\n'.join(ci_preflight._step_block(auth, 'with')[1:])
        provider, = ci_preflight._job_values(inputs, 'workload_identity_provider')
        account, = ci_preflight._job_values(inputs, 'service_account')
        self.assertEqual(provider, 'projects/76767776102/locations/global/'
                                  'workloadIdentityPools/pineforge-github/providers/github-oidc')
        self.assertEqual(account, 'engine-release-toolchainreader@'
                                 'gen-lang-client-0864094636.iam.gserviceaccount.com')
        self.assertEqual(ci_preflight._step_values(auth, 'uses'),
                         ['google-github-actions/auth@7c6bc770dae815cd3e89ee6cdf493a5fab2cc093'])
        for key, expected in (('create_credentials_file', 'false'),
                              ('export_environment_variables', 'false'),
                              ('token_format', 'access_token')):
            self.assertEqual(ci_preflight._job_values(inputs, key), [expected])
        login = ci_preflight._step_named(ci_preflight._steps(x86),
            '      - name: Log in to the private toolchain registry')
        self.assertTrue(login)
        self.assertEqual(ci_preflight._step_values(login, 'env'),
                         ['REGISTRY_ACCESS_TOKEN: ${{ steps.toolchain-auth.outputs.access_token }}'])
        self.assertIn('printf \'%s\' "${REGISTRY_ACCESS_TOKEN}" | docker login '
                      'us-central1-docker.pkg.dev --username oauth2accesstoken --password-stdin', login)
        steps = ci_preflight._steps(x86)
        pull = ci_preflight._step_named(steps,
            '      - name: Pull the private pinned toolchain and record observations')
        self.assertLess(steps.index(auth), steps.index(login))
        self.assertLess(steps.index(login), steps.index(pull))
        missing = self.workflow.replace(auth, '', 1)
        self.assert_refusal(
            missing, 'release.yml prebuilt-x86 must retain step '
            'Authenticate the dedicated toolchain reader with its reviewed command and context')
        for before, after in (
                (provider, provider + '-other'),
                (provider, provider.replace('76767776102', '76767776103')),
                (provider, '${{ vars.TOOLCHAIN_PROVIDER }}'),
                (account, 'other-reader@example.invalid'),
                (account, account.replace('gen-lang-client-0864094636', 'other-project')),
                (account, '${{ vars.TOOLCHAIN_ACCOUNT }}'),
                ('google-github-actions/auth@7c6bc770dae815cd3e89ee6cdf493a5fab2cc093',
                 'google-github-actions/auth@main'),
                ('create_credentials_file: false', 'create_credentials_file: true'),
                ('          create_credentials_file: false\n', ''),
                ('token_format: access_token', 'token_format: id_token'),
                ('          token_format: access_token\n', ''),
                ('export_environment_variables: false', 'export_environment_variables: true'),
                ('          export_environment_variables: false\n', ''),
                ('          workload_identity_provider: ' + provider + '\n', ''),
                ('          service_account: ' + account + '\n', ''),
                ('        id: toolchain-auth\n', ''),
                ('        id: toolchain-auth\n', '        id: toolchain-auth\n        if: false\n'),
                ("github.event_name == 'workflow_dispatch'", "github.event_name == 'pull_request'"),
                ("github.ref == 'refs/heads/main'", "github.ref == 'refs/heads/topic'"),
                ("github.ref == 'refs/heads/main'",
                 "(github.ref == 'refs/heads/main' || startsWith(github.ref, 'refs/tags/'))"),
                ('pineforge-4pass/pineforge-engine/.github/workflows/release.yml@{0}',
                 'pineforge-4pass/pineforge-engine/.github/workflows/other.yml@{0}'),
                ('      contents: read\n      id-token: write',
                 '      contents: write\n      id-token: write'),
                ('--password-stdin', '--password "${REGISTRY_ACCESS_TOKEN}"'),
                ('printf \'%s\' "${REGISTRY_ACCESS_TOKEN}"',
                 'echo "${REGISTRY_ACCESS_TOKEN}"'),
                ('--username oauth2accesstoken', '--username other'),
                ('docker login us-central1-docker.pkg.dev', 'docker login other.pkg.dev'),
                ('${{ steps.toolchain-auth.outputs.access_token }}', '${{ secrets.GITHUB_TOKEN }}'),
                ('          set -euo pipefail\n',
                 '          set -euo pipefail\n          set -x\n'),
                ('          export ENGINE_TOOLCHAIN_IMAGE\n',
                 '          export ENGINE_TOOLCHAIN_IMAGE\n          set -x\n')):
            with self.subTest(before=before):
                self.assert_mutation('prebuilt-x86', before, after)
        changed = self.workflow.replace(auth, auth + '\n' + auth, 1)
        self.assert_refusal(
            changed, 'release.yml prebuilt-x86 must retain exactly its reviewed ordered steps')
        for before, after in (
                (login, ''),
                (login, login + '\n' + login),
                ('          printf \'%s\' "${REGISTRY_ACCESS_TOKEN}" | docker login',
                 '          echo "${REGISTRY_ACCESS_TOKEN}"\n'
                 '          printf \'%s\' "${REGISTRY_ACCESS_TOKEN}" | docker login'),
                ('          printf \'%s\' "${REGISTRY_ACCESS_TOKEN}" | docker login',
                 '          printf \'%s\' "${REGISTRY_ACCESS_TOKEN}" > token.txt\n'
                 '          printf \'%s\' "${REGISTRY_ACCESS_TOKEN}" | docker login'),
                ('          printf \'%s\' "${REGISTRY_ACCESS_TOKEN}" | docker login',
                 '          echo "REGISTRY_ACCESS_TOKEN=${REGISTRY_ACCESS_TOKEN}" >> "$GITHUB_ENV"\n'
                 '          printf \'%s\' "${REGISTRY_ACCESS_TOKEN}" | docker login'),
                ('    outputs:\n', '    env:\n      REGISTRY_ACCESS_TOKEN: '
                 '${{ steps.toolchain-auth.outputs.access_token }}\n    outputs:\n'),
                ('    outputs:\n', '    outputs:\n      registry-token: '
                 '${{ steps.toolchain-auth.outputs.access_token }}\n'),
                ('          retention-days: 7\n', '          retention-days: 7\n'
                 '      - name: Export registry token as an artifact\n'
                 '        uses: actions/upload-artifact@ea165f8d65b6e75b540449e92b4886f43607fa02\n'
                 '        with:\n          name: registry-token\n          path: token.txt\n')):
            with self.subTest(token_custody=before):
                self.assert_mutation('prebuilt-x86', before, after)
        moved = x86.replace(login, '', 1).replace(auth, login + '\n' + auth, 1)
        self.assertNotEqual(moved, x86)
        self.assert_refusal(
            self.workflow.replace(x86, moved, 1),
            'release.yml prebuilt-x86 must retain exactly its reviewed ordered steps')
        for event in ('pull_request', 'pull_request_target'):
            changed = self.workflow.replace('on:\n  workflow_dispatch:\n',
                                             'on:\n  ' + event + ':\n  workflow_dispatch:\n', 1)
            self.assert_refusal(
                changed, 'release.yml split prebuilt must retain exactly its workflow_dispatch '
                'trigger and reviewed inputs')
        for permissions in ('contents: write', 'contents: read\n  id-token: write', 'write-all'):
            changed = self.workflow.replace('permissions:\n  contents: read\n',
                                             'permissions:\n  ' + permissions + '\n', 1)
            self.assert_refusal(
                changed, 'release.yml split prebuilt must retain its read-only workflow permissions, '
                'release-tag environment and default shell')
        for job in ('release', 'prebuilt-arm', 'upload', 'notify-hub'):
            body = _jobs(self.workflow)[job]
            changed = self.workflow.replace(body, body.replace('    steps:\n',
                '    steps:\n' + auth + '\n', 1), 1)
            self.assert_refusal(
                changed, f'release.yml {job} must retain exactly its reviewed ordered steps')
            self.assert_mutation(job, '    permissions:\n', '    permissions:\n      id-token: write\n')
            for leak in ('          echo "${{ steps.toolchain-auth.outputs.access_token }}"\n',
                         '          echo "${REGISTRY_ACCESS_TOKEN}"\n'):
                changed = in_job(self.workflow, job, '        run: |\n',
                                 '        run: |\n' + leak)
                self.assert_refusal(
                    changed, 'release.yml Option C registry token must remain in the exact x86 '
                    'auth output and login step environment only')

    def test_build_hash_and_upload_dependency_refusal_order_mutations_refuse(self):
        self.assertEqual(self.findings(self.workflow), [])
        for job in ('prebuilt-x86', 'prebuilt-arm'):
            for before, after in (
                    ('      contents: read', '      contents: write'),
                    ('      sha256: ${{ steps.pack.outputs.digest }}\n', ''),
                    ('      sha256: ${{ steps.pack.outputs.digest }}', '      sha256: ' + '0' * 64),
                    ('digest=$(sha256sum "${tarball}")', 'digest=' + '0' * 64),
                    ('            echo "digest=${digest}"\n', '            :\n'),
                    ('if-no-files-found: error', 'if-no-files-found: warn'),
                    ('    needs: release\n', '    needs: []\n'),
                    ('    steps:\n', '    container: debian:12\n    steps:\n'),
                    ('    steps:\n', '    services:\n      db:\n        image: postgres:16\n    steps:\n'),
                    ('    steps:\n', '    timeout-minutes: 30\n    steps:\n')):
                with self.subTest(job=job, before=before):
                    self.assert_mutation(job, before, after)
        for before, after in (
                ('    needs: [release, prebuilt-x86, prebuilt-arm]', '    needs: [release, prebuilt-x86]'),
                ('      contents: write', '      contents: read'),
                ('needs.prebuilt-arm.outputs.sha256', 'needs.prebuilt-x86.outputs.sha256'),
                ('sha256sum --check --strict -', 'cat'),
                ('sha256sum --check --strict -', 'sha256sum --check --strict - || true'),
                ('set -euo pipefail', 'set +e'),
                ('name: prebuilt-linux-aarch64', 'name: prebuilt-linux-x86_64'),
                ('if: ${{ !inputs.dry_run }}', 'if: ${{ always() }}')):
            with self.subTest(upload=before):
                self.assert_mutation('upload', before, after)
        body = _jobs(self.workflow)['upload']
        steps = ci_preflight._steps(body)
        verify = ci_preflight._step_named(steps, '      - name: Verify both tarballs against build outputs')
        upload = ci_preflight._step_named(steps, '      - name: Upload to release')
        self.assertLess(steps.index(verify), steps.index(upload))
        changed = self.workflow.replace(body, body.replace(verify, '', 1).replace(
            upload, upload + '\n' + verify, 1), 1)
        self.assert_refusal(
            changed, 'release.yml upload must retain exactly its reviewed ordered steps')

    def test_each_actual_baseline_glibc_and_arm_contract_mutation_refuses(self):
        self.assertEqual(self.findings(self.workflow), [])
        for job in ('prebuilt-x86', 'prebuilt-arm'):
            for before, after in (
                    ('--baseline-root "${BASELINE_DIR}"', '--baseline-root "${STAGE_DIR}"'),
                    ('gh release download v1.10.0', 'gh release download v1.9.0'),
                    ('| sha256sum -c -', '| cat'),
                    ('cb412fbae9e8ba515de41dc31026c77d6c5e309693247bee26bb93c67d3c3543', '0' * 64),
                    ('982b16da2d5f5ee7c274615895484fce36bd740052a14d59b66576dca496d7bb', '0' * 64),
                    ('exit "${checker_rc}"', 'exit 0'),
                    ('"${STAGE_DIR}" --baseline-root', '"${STAGE_DIR}/lib/libpineforge.a" --baseline-root')):
                with self.subTest(job=job, before=before):
                    self.assert_mutation(job, before, after)
        self.assert_mutation('prebuilt-arm', 'runs-on: ubuntu-22.04-arm', 'runs-on: ubuntu-24.04-arm')
        self.assert_mutation('prebuilt-arm', '-DFETCHCONTENT_FULLY_DISCONNECTED=ON',
                             '-DFETCHCONTENT_FULLY_DISCONNECTED=OFF')
        self.assert_mutation('prebuilt-x86', '--consume "${GITHUB_WORKSPACE}"',
                             '--consume "/outside"')

    def test_hosted_diagnostic_rejects_credentials_code_and_non_head_checkout(self):
        path = ROOT / '.github/workflows/prebuilt-hosted-diagnostic.yml'
        workflow = path.read_text()
        self.assertEqual(ci_preflight.prebuilt_hosted_diagnostic_findings(workflow), [])
        for before, after in (
                ('pull_request:', 'pull_request_target:'),
                ('head.repo.full_name == github.repository', 'head.repo.full_name != github.repository'),
                ('head.repo.fork == false', 'head.repo.fork == true'),
                ('github.event.pull_request.head.sha', 'github.sha'),
                ('persist-credentials: false', 'persist-credentials: true'),
                ('contents: read', 'contents: write'),
                ('    steps:\n', '    environment: release\n    steps:\n'),
                ('    steps:\n', '    permissions:\n      id-token: write\n    steps:\n'),
                ('          id\n', '          id\n          docker pull private:latest\n'),
                ('          id\n', '          id\n          docker run private:latest\n'),
                ('          id\n', '          id\n          cmake --build build\n'),
                ('          id\n', '          id\n          python3 scripts/test_ci_preflight.py\n'),
                ('          id\n', '          id\n          gh api repos/example/engine\n'),
                ('          id\n', '          id\n          echo "${{ secrets.DEPLOY_TOKEN }}"\n'),
                ('    steps:\n', '    timeout-minutes: 5\n    steps:\n')):
            with self.subTest(before=before):
                self.assertIn(before, workflow)
                changed = workflow.replace(before, after, 1)
                self.assertNotEqual(changed, workflow)
                self.assertTrue(ci_preflight.prebuilt_hosted_diagnostic_findings(changed))
                self.assertTrue(ci_preflight.runner_findings({'prebuilt-hosted-diagnostic.yml': changed}))
        auth = ci_preflight._step_named(
            ci_preflight._steps(_jobs(self.workflow)['prebuilt-x86']),
            '      - name: Authenticate the dedicated toolchain reader')
        self.assertTrue(auth)
        changed = workflow.replace('    steps:\n', '    steps:\n' + auth + '\n', 1)
        self.assertNotEqual(changed, workflow)
        self.assertTrue(ci_preflight.prebuilt_hosted_diagnostic_findings(changed))
        self.assertTrue(ci_preflight.runner_findings({'prebuilt-hosted-diagnostic.yml': changed}))


class MacosJobRunner(unittest.TestCase):
    """The macOS jobs: build of macos.yml; play, mac-archive and guide of macos-parity.yml.

    Only play has a credential, the read key of the corpus in its checkout step."""

    PARITY = '''name: macOS parity
on:
  pull_request:
    paths:
      - '.github/workflows/macos-parity.yml'
  workflow_dispatch:
permissions:
  contents: read
jobs:
  play:
    strategy:
      fail-fast: false
      matrix:
        runner: [macos-26, ubuntu-24.04]
        part: [1, 2, 3, 4]
    runs-on: ${{ matrix.runner }}
    steps:
      - run: python3 scripts/macos_parity.py play --part ${{ matrix.part }}
  compare:
    needs: play
    runs-on: ubuntu-24.04
    steps:
      - run: python3 scripts/macos_parity.py compare
  mac-archive:
    runs-on: macos-26
    steps:
      - run: bash scripts/build_prebuilt_macos.sh v2.0.0 2.0.0 made
  guide:
    needs: mac-archive
    runs-on: macos-26
    steps:
      - run: source page.sh
'''

    WORKFLOW = '''name: macOS build
on:
  pull_request:
    branches: [main]
permissions:
  contents: read
jobs:
  build:
    runs-on: macos-26
    steps:
      - run: cmake -S . -B build
'''

    def test_the_pinned_job_is_admitted(self):
        self.assertEqual(ci_preflight.runner_findings({'macos.yml': self.WORKFLOW}), [])

    def test_another_label_job_file_or_a_credential_is_refused(self):
        for before, after in (
                ('macos-26', 'macos-latest'), ('macos-26', 'macos-26-large'), ('macos-26', 'ubuntu-24.04'),
                ('  build:\n', '  other:\n'),
                ('    steps:\n', '    environment: release\n    steps:\n'),
                ('    steps:\n', '    permissions:\n      id-token: write\n    steps:\n'),
                ('cmake -S', 'echo "${{ secrets.DEPLOY_TOKEN }}"; cmake -S')):
            with self.subTest(before=before, after=after):
                changed = self.WORKFLOW.replace(before, after, 1)
                self.assertNotEqual(changed, self.WORKFLOW)
                self.assertTrue(ci_preflight.runner_findings({'macos.yml': changed}))
        self.assertTrue(ci_preflight.runner_findings({'other.yml': self.WORKFLOW}))

    def test_the_parity_jobs_are_admitted(self):
        live = (ROOT / '.github/workflows/macos-parity.yml').read_text()
        for workflow in (self.PARITY, live):
            self.assertEqual(ci_preflight.runner_findings({'macos-parity.yml': workflow}), [])

    def test_the_corpus_key_stands_in_the_checkout_step_of_play_alone(self):
        step, name = ci_preflight.CORPUS_CHECKOUT_STEP, 'macos-parity.yml'
        workflow = in_job(self.PARITY, 'play', '    steps:\n', '    steps:\n' + step)
        self.assertEqual(ci_preflight.runner_findings({name: workflow}), [])
        for title, changed in {
                'another job': in_job(self.PARITY, 'compare', '    steps:\n', '    steps:\n' + step),
                'another job on a Mac': in_job(self.PARITY, 'guide', '    steps:\n', '    steps:\n' + step),
                'twice': workflow.replace(step, step + step),
                'another key': workflow.replace('PINEFORGE_CORPUS_READ_KEY', 'PINEFORGE_APP_PRIVATE_KEY'),
                'a key that stays behind': workflow.replace(
                    'persist-credentials: false', 'persist-credentials: true'),
                'a step that runs code': workflow.replace(
                    '      - run: python3 scripts/macos_parity.py play',
                    '      - env:\n          KEY: ${{ secrets.PINEFORGE_CORPUS_READ_KEY }}\n'
                    '        run: python3 scripts/macos_parity.py play')}.items():
            with self.subTest(title=title):
                self.assertNotEqual(changed, workflow)
                self.assertIn(f'{name} must use no secret but the read key of the corpus, '
                              'in the checkout step of play',
                              ci_preflight.runner_findings({name: changed}))
        self.assertTrue(ci_preflight.runner_findings(
            {'macos.yml': self.WORKFLOW.replace('    steps:\n', '    steps:\n' + step)}))

    def test_only_play_with_its_exact_matrix_takes_its_image_from_a_matrix(self):
        path = '.github/workflows/macos-parity.yml'
        self.assertEqual(admit_yaml_findings({path: self.PARITY}), [])
        for before, after in (
                ('part: [1, 2, 3, 4]', 'part: [1]'),
                ('    needs: mac-archive\n    runs-on: macos-26\n',
                 '    needs: mac-archive\n    runs-on: ${{ matrix.runner }}\n')):
            with self.subTest(after=after):
                changed = self.PARITY.replace(before, after, 1)
                self.assertNotEqual(changed, self.PARITY)
                self.assertRegex('\n'.join(admit_yaml_findings({path: changed})),
                                 'every runs-on must be a literal value')
        self.assertTrue(admit_yaml_findings({'.github/workflows/other.yml': self.PARITY}))

    def test_another_matrix_job_event_right_or_secret_is_refused(self):
        for before, after in (
                ('[macos-26, ubuntu-24.04]', '[macos-26]'),
                ('[macos-26, ubuntu-24.04]', '[macos-latest, ubuntu-24.04]'),
                ('part: [1, 2, 3, 4]', 'part: [1]'),
                ('runs-on: ${{ matrix.runner }}', 'runs-on: macos-26'),
                ('  play:\n', '  other:\n'),
                ('  compare:\n', '  other:\n'),
                ('  workflow_dispatch:\n', '  push:\n'),
                ('contents: read', 'contents: write'),
                ('    steps:\n', '    environment: release\n    steps:\n'),
                ('    steps:\n', '    permissions:\n      id-token: write\n    steps:\n'),
                ('play --part', 'play --token ${{ secrets.DEPLOY_TOKEN }} --part')):
            with self.subTest(before=before, after=after):
                changed = self.PARITY.replace(before, after, 1)
                self.assertNotEqual(changed, self.PARITY)
                self.assertTrue(ci_preflight.runner_findings({'macos-parity.yml': changed}))
        self.assertTrue(ci_preflight.runner_findings({'other.yml': self.PARITY}))


class HostedReleaseAdmission(unittest.TestCase):
    """Keep the hosted release migration bound to its protected surface."""

    def setUp(self):
        self.sources = [(ROOT / path).read_text() for path in CI_SOURCES]
        named = {Path(path).name for path in CI_SOURCES}
        self.others = {
            name: (ROOT / '.github/workflows' / name).read_text()
            for name in ('release.yml', 'release-ruleset-probe.yml',
                         'promote-baseline.yml')
            if name not in named
        }
        self.legacy = legacy_release_workflow(self.others['release.yml'])

    def findings(self, workflow):
        return ci_workflow_findings(
            *self.sources, others={**self.others, 'release.yml': workflow})

    def hosted_workflow(self):
        workflow = self.legacy
        for job in ('release', 'notify-hub'):
            workflow = in_job(
                workflow, job, f'    runs-on: {RELEASE_RUNNER}\n',
                f'    runs-on: {HOSTED_X86}\n')
        legacy_glibc = '''      # Both dry-run and publication inspect every installed .a/.so/.so.*.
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
          printf '%s\\n' "${checker_rc}" > "${log}/exitcode.txt"
          cat "${log}/stdout.jsonl"
          cat "${log}/stderr.txt" >&2
          exit "${checker_rc}"'''
        archive_glibc = '''      # The glibc comparison baseline is this triple's archive from the v1.10.0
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
          gh release download v1.10.0 --repo "${GITHUB_REPOSITORY}" \\
            --pattern "${archive}" --dir "${root}/download"
          echo "${digest}  ${root}/download/${archive}" | sha256sum -c -
          tar -xzf "${root}/download/${archive}" -C "${root}/tree" \\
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
          printf '%s\\n' "${checker_rc}" > "${log}/exitcode.txt"
          cat "${log}/stdout.jsonl"
          cat "${log}/stderr.txt" >&2
          exit "${checker_rc}"'''
        return in_job(workflow, 'prebuilt', legacy_glibc, archive_glibc)

    def test_legacy_isolated_release_form_remains_admitted(self):
        self.assertEqual(self.findings(self.legacy), [])

    def test_hosted_release_and_notify_hub_form_is_admitted(self):
        hosted = self.hosted_workflow()
        self.assertEqual(self.findings(hosted), [])
        for job in ('release', 'notify-hub'):
            body = _jobs(hosted)[job]
            self.assertEqual(
                ci_preflight._job_values(body, 'runs-on', unquote=False),
                [HOSTED_X86])
            self.assertEqual(
                ci_preflight._job_values(body, 'environment', unquote=False),
                ['release'])

    def test_hosted_release_requires_the_protected_environment(self):
        hosted = self.hosted_workflow()
        for job in ('release', 'notify-hub'):
            changed = in_job(hosted, job, '    environment: release\n', '')
            findings = self.findings(changed)
            self.assertIn(
                f'release.yml job {job} must use environment release '
                'on its protected release job',
                findings)
            self.assertIn(
                f'release.yml job {job}: App-token minting/private-key use '
                'requires a literal, non-empty environment; review other minting methods by hand',
                findings)

    def test_hosted_release_refuses_self_hosted_and_larger_runner_forms(self):
        hosted = self.hosted_workflow()
        for runner in (RELEASE_RUNNER, '["self-hosted","ubuntu-24.04"]',
                       'ubuntu-24.04-large'):
            for job in ('release', 'notify-hub'):
                with self.subTest(job=job, runner=runner):
                    changed = in_job(
                        hosted, job, f'    runs-on: {HOSTED_X86}\n',
                        f'    runs-on: {runner}\n')
                    self.assertNotEqual(self.findings(changed), [])

    def test_release_credentials_do_not_enter_a_neighbor_job(self):
        hosted = self.hosted_workflow()
        mutations = (
            ('    environment: release\n', 'environment'),
            ('    env:\n      RELEASE_KEY: ${{ secrets.PINEFORGE_APP_PRIVATE_KEY }}\n',
             'private key'),
        )
        for replacement, label in mutations:
            with self.subTest(surface=label):
                changed = in_job(
                    hosted, 'prebuilt', '    steps:\n',
                    replacement + '    steps:\n')
                findings = self.findings(changed)
                self.assertIn(
                    'release.yml job prebuilt must not receive the protected release '
                    'environment or release credentials',
                    findings)

    def test_hosted_prebuilt_archive_comparison_is_ordered_and_pinned(self):
        hosted = self.hosted_workflow()
        expected = ('release.yml prebuilt must retain the credential-free Bookworm build, '
                    'ARM Eigen setup, all-library glibc gate and packed-archive consumer '
                    'before upload; the hosted form also pins its released-archive comparison')
        self.assertEqual(self.findings(hosted), [])
        mutations = (
            ('gh release download v1.10.0 --repo "${GITHUB_REPOSITORY}"',
             'gh release download v1.9.0 --repo "${GITHUB_REPOSITORY}"'),
            ('cb412fbae9e8ba515de41dc31026c77d6c5e309693247bee26bb93c67d3c3543',
             '0000000000000000000000000000000000000000000000000000000000000000'),
            ('-C "${root}/tree" \\\n            --no-same-owner',
             '-C "${root}/download" \\\n            --no-same-owner'),
            ('--baseline-root "${BASELINE_DIR}"',
             '--baseline-root "${RUNNER_TEMP}"'),
            ('echo "BASELINE_DIR=${root}/tree" >> "${GITHUB_ENV}"', ''),
        )
        for before, after in mutations:
            with self.subTest(before=before):
                changed = in_job(hosted, 'prebuilt', before, after)
                self.assertIn(expected, self.findings(changed))


class WorkflowEventFleets(unittest.TestCase):
    """Fleet expectations come from events and call edges, never file names."""

    def workflows(self):
        return {path.name: path.read_text()
                for path in sorted((ROOT / '.github/workflows').iterdir())
                if path.suffix in ('.yml', '.yaml')}

    def test_workflow_inventories_match_live_files_and_orphans_still_fail(self):
        workflows = self.workflows()
        for name, inventory in (
                ('commands', JOB_COMMANDS),
                ('hosted and GKE pins', ci_preflight.HOSTED_JOB_RUNNERS),
                ('GKE pins', ci_preflight.GKE_JOB_RUNNERS),
                ('release pins', ci_preflight.RELEASE_JOB_RUNNERS)):
            with self.subTest(inventory=name):
                self.assertEqual(set(inventory) - workflows.keys(), set())
        action_sources = {
            path.relative_to(ROOT).as_posix()
            for path in (ROOT / '.github/actions').rglob('*')
            if path.is_file() and path.name in ('action.yml', 'action.yaml')}
        self.assertEqual(ci_preflight.TRUSTED_CACHE_FILES - workflows.keys() - action_sources,
                         set())
        self.assertEqual(ci_preflight.workflow_fleet_findings(workflows), [])
        orphan = ('on: workflow_call\njobs:\n  inspect:\n'
                  f'    runs-on: {PR_RUNNER}\n'
                  '    steps:\n      - run: "true"\n')
        self.assertEqual(ci_preflight.workflow_fleet_findings({'orphan.yml': orphan}),
                         ['orphan.yml must have a reachable event for fleet routing'])

    def test_post_events_require_post_fleet_except_the_fixed_hosted_job(self):
        workflows = self.workflows()
        post_events = {'push', 'schedule', 'workflow_dispatch'}
        checked = 0
        for name, workflow in workflows.items():
            events = ci_preflight._events(workflow)
            self.assertIsNotNone(events, name)
            # The isolated release/promotion policy has its own negative controls.
            if name in ci_preflight.RELEASE_JOB_RUNNERS:
                continue
            if not events & post_events:
                continue
            if name == ci_preflight.MAC_PARITY_WORKFLOW:
                continue  # A pull request starts it, too. MacosJobRunner has its controls.
            self.assertNotIn('pull_request', events, name)
            for job, body in _jobs(workflow).items():
                if ci_preflight._job_values(body, 'uses'):
                    continue  # The graph check below follows every local call.
                checked += 1
                if name == 'native-live.yml':
                    self.assertEqual(ci_preflight._job_values(body, 'runs-on'),
                                     [NATIVE_HOSTED_RUNNERS[job]])
                    self.assertNotIn('PF_CI_LABELS', body)
                    continue
                if job in EXPECTED_GKE_JOBS.get(name, {}):
                    self.assertEqual(ci_preflight._job_values(body, 'runs-on'),
                                     [EXPECTED_GKE_JOBS[name][job]])
                    if name == 'ci-post.yml' and job != 'preflight':
                        self.assertNotIn('PF_CI_LABELS', body)
                    continue
                if job in LIGHT_JOB_IDS.get(name, ()):
                    runner = EXPECTED_LIGHT_GKE_JOBS.get(name, {}).get(job, 'ubuntu-24.04')
                    self.assertEqual(ci_preflight._job_values(body, 'runs-on'), [runner])
                    continue
                # Every other post-merge job runs on the hosted x86 image.
                self.assertEqual(ci_preflight._job_values(body, 'runs-on', unquote=False),
                                 [HOSTED_X86], f'{name} job {job}')
        self.assertGreater(checked, 0)
        self.assertEqual(ci_preflight.workflow_fleet_findings(workflows), [])
        for event in ('push', 'schedule', 'workflow_dispatch'):
            name = 'event-contract-' + event + '.yml'
            valid = (f'on:\n  {event}:\njobs:\n  inspect:\n'
                     '    runs-on: gke-2cpu-4gb-amd64\n'
                     '    steps:\n      - run: "true"\n')
            self.assertIn(f'{name} job inspect may use GKE routing only at its exact pinned job and label',
                          ci_preflight.runner_findings({name: valid}))
            # An unpinned job on the hosted x86 image is accepted; any other image is refused.
            hosted = valid.replace('    runs-on: gke-2cpu-4gb-amd64\n', runner_declaration(POST_RUNNER), 1)
            self.assertNotEqual(hosted, valid)
            self.assertNotIn(f'{name} job inspect must run on {POST_RUNNER} for post-merge events',
                             ci_preflight.runner_findings({name: hosted}))
            wrong = hosted.replace(runner_declaration(POST_RUNNER), runner_declaration('ubuntu-22.04'), 1)
            self.assertNotEqual(wrong, hosted)
            self.assertIn(f'{name} job inspect must run on {POST_RUNNER} for post-merge events',
                          ci_preflight.runner_findings({name: wrong}))

    def test_pull_request_workflows_never_name_post_fleet(self):
        workflows = self.workflows()
        checked = 0
        for name, workflow in workflows.items():
            events = ci_preflight._events(workflow) or set()
            if 'pull_request' not in events:
                continue
            checked += 1
            both = {'workflow_dispatch'} if name == ci_preflight.MAC_PARITY_WORKFLOW else set()
            self.assertLessEqual(events & {'push', 'schedule', 'workflow_dispatch'}, both, name)
            self.assertNotIn('gkp-', workflow, name)
            self.assertIsNone(ci_preflight._RETIRED_VM_LABEL.search(workflow), name)
        self.assertGreater(checked, 0)
        # Reusable workflows inherit the caller's event, including nested calls.
        self.assertEqual(ci_preflight.workflow_fleet_findings(workflows), [])

    def test_post_fleet_mutation_on_pr_job_is_refused(self):
        for suffix in ('.yml', '.yaml'):
            name = 'arbitrary-pr-name' + suffix
            pr = ('on:\n  pull_request:\njobs:\n  inspect:\n'
                  f'    runs-on: {HOSTED_X86}\n'
                  '    steps:\n      - run: "true"\n')
            self.assertEqual(ci_preflight.runner_findings({name: pr}), [])
            # Neither the retired post-merge GKE label nor the retired self-hosted PR
            # array may route a pull_request job; only the hosted x86 image does.
            for retired in (GKE_2, LEGACY_PR_RUNNER):
                post = pr.replace(runner_declaration(HOSTED_X86), runner_declaration(retired), 1)
                # Post jobs need an exact inventory pin even on a trusted event.
                unpinned_post = post.replace('  pull_request:', '  push:', 1)
                self.assertIn(f'{name} job inspect must run on {HOSTED_X86} for post-merge events',
                              ci_preflight.runner_findings({name: unpinned_post}))
                self.assertNotEqual(post, pr)
                finding = f'{name} job inspect must run on {HOSTED_X86} for pull_request'
                self.assertIn(finding, ci_preflight.runner_findings({name: post}))
                # Renaming a file, adding an if, or hiding the job behind a local
                # workflow call cannot turn a PR into a post-merge run.
                guarded = post.replace('    runs-on:', '    if: false\n    runs-on:', 1)
                self.assertIn(finding, ci_preflight.runner_findings({name: guarded}))
                caller = ('on:\n  pull_request:\njobs:\n  call:\n'
                          '    uses: ./.github/workflows/nested.yml\n')
                nested = ('on:\n  workflow_call:\njobs:\n  call:\n'
                          '    uses: ./.github/workflows/leaf.yml\n')
                leaf = post.replace('  pull_request:', '  workflow_call:', 1)
                self.assertIn(f'leaf.yml job inspect must run on {HOSTED_X86} for pull_request',
                              ci_preflight.runner_findings({name: caller, 'nested.yml': nested,
                                                            'leaf.yml': leaf}))

    def test_release_pool_labels_are_refused_on_real_pull_request_jobs(self):
        workflows = self.workflows()
        original = workflows['ci.yml']
        self.assertEqual(ci_preflight._events(original), {'pull_request'})
        self.assertEqual(ci_preflight.runner_findings(workflows), [])
        for runner in ('["self-hosted","pf-ci","pf-ci-release"]',
                       *(f'["self-hosted","{label}"]' for label in RETIRED_VM_LABELS)):
            with self.subTest(runner=runner):
                changed = in_job(original, 'authz',
                                 '    runs-on: ubuntu-24.04\n',
                                 f'    runs-on: {runner}\n')
                self.assertNotEqual(changed, original)
                self.assertIn('ci.yml job authz may use release pool labels '
                              'only in a pinned isolated release job',
                              ci_preflight.runner_findings({**workflows, 'ci.yml': changed}))
                # A new filename has no job pin to rely on.
                self.assertIn('arbitrary-pr.yml job authz may use release pool labels '
                              'only in a pinned isolated release job',
                              ci_preflight.runner_findings({'arbitrary-pr.yml': changed}))

    def test_release_keeps_its_current_pool_and_refuses_the_retired_label(self):
        release = self.workflows()['release.yml']
        self.assertEqual(ci_preflight._events(release), {'workflow_dispatch'})
        self.assertEqual(ci_preflight._job_values(_jobs(release)['release'], 'runs-on'),
                         [HOSTED_X86])
        self.assertEqual(ci_preflight.runner_findings({'release.yml': release}), [])
        changed = in_job(release, 'release',
                         f'    runs-on: {HOSTED_X86}\n',
                         '    runs-on: ["self-hosted","pf-ci","pf-ci-release"]\n')
        self.assertNotEqual(changed, release)
        self.assertIn(f'release.yml job release must run on {HOSTED_X86} '
                      '(hosted)', ci_preflight.runner_findings({'release.yml': changed}))

    def test_flat_peak_release_pool_has_no_unproven_reusable_exception(self):
        workflows = self.workflows()
        original = ('on: workflow_call\njobs:\n  corpus-parity-subset:'
                    + _jobs(workflows['gke-pr.yml'])['corpus-parity-subset'])
        self.assertEqual(ci_preflight._events(original), {'workflow_call'})
        self.assertEqual(ci_preflight.runner_findings(workflows), [])
        for label in ('pf-ci-release', *RETIRED_VM_LABELS):
            flat = in_job(original, 'corpus-parity-subset', runner_declaration(HOSTED_X86),
                          runner_declaration(f'["self-hosted","{label}"]'))
            self.assertNotEqual(flat, original)
            finding = ('flat-peak.yml job corpus-parity-subset may use release pool labels '
                       'only in a pinned isolated release job')
            with self.subTest(label=label, caller='none'):
                self.assertIn(finding, ci_preflight.runner_findings({'flat-peak.yml': flat}))
            # A PR caller and a trusted post-merge caller both fail: this
            # event-only graph does not prove that a caller is release.yml.
            for name, job, callee in (
                    ('ci.yml', 'authz', None),
                    ('ci-post.yml', 'corpus-parity-subset', 'corpus-parity.yml')):
                with self.subTest(label=label, caller=name):
                    caller = (in_job(workflows[name], job,
                                     f'    uses: ./.github/workflows/{callee}\n',
                                     '    uses: ./.github/workflows/flat-peak.yml\n')
                              if callee else workflows[name] +
                              '\n  call:\n    uses: ./.github/workflows/flat-peak.yml\n')
                    self.assertNotEqual(caller, workflows[name])
                    self.assertIn(finding, ci_preflight.runner_findings(
                        {**workflows, name: caller, 'flat-peak.yml': flat}))

    def test_release_pins_cannot_hide_pull_request_callers(self):
        workflows = self.workflows()
        self.assertEqual(ci_preflight.runner_findings(workflows), [])
        for callee in ('release.yml', 'promote-baseline.yml'):
            with self.subTest(callee=callee):
                caller = (workflows['ci.yml'] +
                          f'\n  call:\n    uses: ./.github/workflows/{callee}\n')
                self.assertNotEqual(caller, workflows['ci.yml'])
                self.assertIn(f'{callee} must not admit untrusted caller events to isolated release jobs',
                              ci_preflight.runner_findings({**workflows, 'ci.yml': caller}))

    def test_post_arm_build_rejects_the_amd64_post_fleet(self):
        # The arm64 build is ci-post's smoke-arm job (every CI round fits 15 minutes).
        workflows = self.workflows()
        post = workflows['ci-post.yml']
        self.assertIn('smoke-arm', _jobs(post))
        self.assertEqual(ci_preflight.runner_findings(workflows), [])
        changed = in_job(post, 'smoke-arm', runner_declaration(HOSTED_ARM),
                         f'    runs-on: {POST_RUNNER}\n')
        self.assertNotEqual(changed, post)
        findings = ci_preflight.runner_findings({**workflows, 'ci-post.yml': changed})
        self.assertIn(f'ci-post.yml job smoke-arm must run on {HOSTED_ARM}', findings)
        for scope, before, after in (
                (None, '\nenv:\n', f"\nenv:\n  PF_CI_LABELS: '{POST_RUNNER}'\n"),
                ('smoke-arm', '    steps:\n',
                 f"    env:\n      PF_CI_LABELS: '{POST_RUNNER}'\n    steps:\n")):
            with self.subTest(metadata_scope=scope):
                changed = in_job(post, scope, before, after)
                self.assertNotEqual(changed, post)
                self.assertIn('ci-post.yml job smoke-arm must not set PF_CI_LABELS '
                              'on a pinned verification job',
                              ci_preflight.runner_findings({**workflows, 'ci-post.yml': changed}))

    def test_post_split_preserves_all_matrix_check_names(self):
        # Expand the actual matrix and name expressions so a missing cell or
        # a changed display name cannot silently change the required checks.
        def names(body):
            template, = ci_preflight._job_values(body, 'name')
            types = re.search(r'^        build_type: \[([^\]]+)\]$', body, re.MULTILINE)
            self.assertIsNotNone(types, 'each smoke job names its build types')
            rendered = []
            for build_type in (value.strip() for value in types.group(1).split(',')):
                name = re.sub(r'\$\{\{\s*matrix\.build_type\s*\}\}', build_type, template)
                self.assertNotIn('${{', name)
                rendered.append(name)
            return rendered

        workflows = self.workflows()
        post = workflows['ci-post.yml']
        jobs = _jobs(post)
        self.assertIn('smoke', jobs)
        self.assertIn('smoke-arm', jobs)
        self.assertNotIn('build-macos', jobs)
        # expectation corrected: 10 -> 4, because every CI round fits 15 minutes: the
        # amd64 leg aggregates and the eight arm64 shard cells are now one Release and
        # one Debug smoke cell per hosted platform.
        expected = [f'build ({platform}, {build_type})'
                    for platform in ('ubuntu-24.04', 'ubuntu-24.04-arm')
                    for build_type in ('Release', 'Debug')]
        self.assertEqual(len(expected), 4)
        self.assertCountEqual(names(jobs['smoke']) + names(jobs['smoke-arm']), expected)
        self.assertEqual(ci_preflight.runner_findings(workflows), [])
        for job, platform in (('smoke', 'ubuntu-24.04'), ('smoke-arm', 'ubuntu-24.04-arm')):
            with self.subTest(job=job):
                changed = in_job(post, job, f'    name: build ({platform}, ',
                                 f'    name: build smoke ({platform}, ')
                self.assertNotEqual(changed, post)
                mutated = _jobs(changed)
                self.assertNotEqual(sorted(names(mutated['smoke']) + names(mutated['smoke-arm'])),
                                    sorted(expected))
                self.assertIn(f'ci-post.yml {job} legs must keep their names: '
                              f'build ({platform}, ' + '${{ matrix.build_type }})',
                              ci_preflight.runner_findings({**workflows, 'ci-post.yml': changed}))

    def test_post_hosted_exception_refuses_jobs_outside_the_fixed_allowlist(self):
        post = ('on: workflow_dispatch\njobs:\n  smoke-arm:\n'
                + runner_declaration(HOSTED_ARM) + '    steps:\n      - run: "true"\n')
        # The pinned arm64 image is accepted only at its exact job.
        self.assertEqual(ci_preflight.workflow_fleet_findings({'ci-post.yml': post}), [])
        for runner in ('ubuntu-latest', 'ubuntu-24.04-arm', 'ubuntu-22.04', 'macos-26', GKE_ARM):
            changed = post + ('\n  unexpected:\n    runs-on: ' + runner
                              + '\n    steps:\n      - run: "true"\n')
            self.assertNotEqual(changed, post)
            self.assertIn(f'ci-post.yml job unexpected must run on {POST_RUNNER} for post-merge events',
                          ci_preflight.runner_findings({'ci-post.yml': changed}))
        workflows = self.workflows()
        original = workflows['ci-post.yml']
        for wrong in ('ubuntu-latest', 'ubuntu-22.04-arm', HOSTED_X86, GKE_ARM):
            changed = in_job(original, 'smoke-arm', runner_declaration(HOSTED_ARM),
                             f'    runs-on: {wrong}\n')
            self.assertNotEqual(changed, original)
            self.assertIn(f'ci-post.yml job smoke-arm must run on {HOSTED_ARM}',
                          ci_preflight.runner_findings({**workflows, 'ci-post.yml': changed}))

    def test_post_hosted_exception_never_applies_to_pull_request(self):
        post = ('on: workflow_dispatch\njobs:\n  smoke-arm:\n'
                + runner_declaration(HOSTED_ARM) + '    steps:\n      - run: "true"\n')
        self.assertEqual(ci_preflight.workflow_fleet_findings({'ci-post.yml': post}), [])
        pr = post.replace('on: workflow_dispatch', 'on: pull_request', 1)
        self.assertNotEqual(pr, post)
        # The arm64 pin is a post-merge exception: a pull_request-reachable copy of the
        # job is held to the PR image, so the arm image is refused there.
        finding = f'ci-post.yml job smoke-arm must run on {PR_RUNNER} for pull_request'
        self.assertIn(finding, ci_preflight.runner_findings({'ci-post.yml': pr}))
        changed = pr.replace(runner_declaration(HOSTED_ARM), '    runs-on: ubuntu-latest\n', 1)
        self.assertNotEqual(changed, pr)
        self.assertIn(finding, ci_preflight.runner_findings({'ci-post.yml': changed}))
        # Reusable calls must not make the fixed hosted exception PR-reachable.
        caller = ('on: pull_request\njobs:\n  call:\n'
                  '    uses: ./.github/workflows/ci-post.yml\n')
        callee = changed.replace('on: pull_request', 'on: workflow_call', 1)
        self.assertNotEqual(callee, changed)
        self.assertIn(finding, ci_preflight.runner_findings(
            {'pr.yml': caller, 'ci-post.yml': callee}))


# ci-post keeps only smoke legs (every CI round fits 15 minutes): the full
# Release, Debug, sanitizers and kernel profiles run in the lab's verify.
POST_FLEET_CASES = (
    ('ci-post.yml', 'smoke', 'Release and Debug smoke'),
    ('ci-post.yml', 'smoke-arm', 'arm64 Release and Debug smoke'),
    ('ci-post.yml', 'sanitizers', 'sanitizer smoke'),
    ('native-live.yml', 'native-live-shards', 'native'),
    ('native-live.yml', 'native-live', 'live-sanitizers'),
    ('native-live.yml', 'native-live', 'live-tsan'),
)
PAID_RUNNER_LABELS = (
    'pf-linux-x64-16', 'pf-linux-x64-32', 'pf-linux-x64-64', 'pf-linux-x64-128',
    'pf-linux-arm64-2', 'pf-linux-arm64-16', 'pf-linux-arm64-64', 'pf-linux-arm64-128',
    'ubuntu-24.04-larger', 'ubuntu-24.04-xlarge', 'macos-26-large',
)

def runner_declaration(runner):
    """Render scalar pins and legacy mappings used by refusal controls."""
    if runner.startswith('group: '):
        group, label = runner.removeprefix('group: ').split(' labels: ')
        return f'    runs-on:\n      group: {group}\n      labels: {label}\n'
    return f'    runs-on: {runner}\n'


def hosted_suffix(name, job):
    """Text the checker appends to its `must run on` finding for a hosted pin.

    The exact-pin tables (EXPECTED_GKE_JOBS and EXPECTED_LIGHT_GKE_JOBS, historical
    names for the hosted per-job pins) report the bare label. A job pinned only
    through the hosted table (ci.yml authz, the gke-pr admission jobs, docs, the
    docs-post build and the rerun controller) reports ' (hosted)'.
    """
    exact = {**EXPECTED_GKE_JOBS.get(name, {}), **EXPECTED_LIGHT_GKE_JOBS.get(name, {})}
    return '' if job in exact else ' (hosted)'


class LightGkeRunnerPolicy(unittest.TestCase):
    def workflows(self):
        workflows = {path.name: path.read_text()
                     for path in sorted((ROOT / '.github/workflows').iterdir())
                     if path.suffix in ('.yml', '.yaml')}
        # Supply the requested routes even before the real workflows are moved.
        for name, pins in EXPECTED_LIGHT_GKE_JOBS.items():
            for job, runner in pins.items():
                before = ci_preflight._job_values(
                    _jobs(workflows[name])[job], 'runs-on', unquote=False)
                self.assertEqual(len(before), 1)
                workflows[name] = in_job(
                    workflows[name], job, runner_declaration(before[0]),
                    runner_declaration(runner))
        return workflows

    def test_light_scalar_routes_and_unchanged_proof_routes_are_accepted(self):
        workflows = self.workflows()
        self.assertEqual(ci_preflight.runner_findings(workflows), [])
        for name, pins in EXPECTED_LIGHT_GKE_JOBS.items():
            for job, runner in pins.items():
                with self.subTest(workflow=name, job=job):
                    body = _jobs(workflows[name])[job]
                    self.assertEqual(ci_preflight._job_values(
                        body, 'runs-on', unquote=False), [runner])
                    # Retired GKE labels and the retired self-hosted PR array stay refused.
                    for wrong in ('ubuntu-latest', 'ubuntu-22.04', 'ubuntu-24.04-arm',
                                  LEGACY_PR_RUNNER,
                                  f'["{runner}"]', f'"{runner}"',
                                  f'group: gke-runners labels: {GKE_2}',
                                  "${{ 'gke-2cpu-4gb-amd64' }}",
                                  GKE_2, GKE_4):
                        changed = in_job(workflows[name], job,
                                         runner_declaration(runner),
                                         runner_declaration(wrong))
                        self.assertNotEqual(changed, workflows[name])
                        self.assertIn(f'{name} job {job} must run on {runner}',
                                      ci_preflight.runner_findings(
                                          {**workflows, name: changed}))

    def test_scalar_authz_headers_keep_the_verbatim_canon_and_refusal(self):
        workflows = self.workflows()
        for name, aggregate in (('ci-post.yml', 'build-gate'),
                                ('native-live.yml', 'native-live-gate')):
            self.assertEqual(ci_preflight.authz_workflow_findings(
                workflows[name], name, aggregate), [])
        for name in ('corpus-parity.yml', 'docs-post.yml'):
            self.assertEqual(ci_preflight.gated_workflow_findings(workflows[name], name), [])
        for name in ('ci-post.yml', 'native-live.yml', 'corpus-parity.yml', 'docs-post.yml'):
            changed = in_job(workflows[name], 'authz', '          set -eu\n',
                             '          set -u\n')
            validator = (ci_preflight.gated_workflow_findings(changed, name)
                         if name in ('corpus-parity.yml', 'docs-post.yml') else
                         ci_preflight.authz_workflow_findings(
                             changed, name, 'build-gate' if name == 'ci-post.yml'
                             else 'native-live-gate'))
            self.assertIn(f'{name} must start with the verbatim canon authz job', validator)

    def test_probe_and_promotion_guard_pins_accept_only_the_new_runner(self):
        workflows = self.workflows()
        self.assertEqual(ci_preflight.release_rulesets_probe_workflow_findings(
            workflows['release-ruleset-probe.yml'], workflows['release.yml']), [])
        guard = '  promote-guard:' + _jobs(workflows['promote-baseline.yml'])['promote-guard']
        self.assertEqual(ci_preflight._code(guard), ci_preflight._code(ci_preflight.PROMOTE_GUARD))
        # The retired GKE label (and any other image) no longer matches the pinned text.
        for retired in (GKE_2, 'ubuntu-latest', 'ubuntu-22.04'):
            old_probe = in_job(workflows['release-ruleset-probe.yml'], 'authz',
                               runner_declaration('ubuntu-24.04'), runner_declaration(retired))
            self.assertIn(RULESETS_PROBE_FINDING,
                          ci_preflight.release_rulesets_probe_workflow_findings(
                              old_probe, workflows['release.yml']))
        old_guard = in_job(workflows['promote-baseline.yml'], 'promote-guard',
                           runner_declaration('ubuntu-24.04'), runner_declaration('ubuntu-latest'))
        self.assertNotEqual(ci_preflight._code(
            '  promote-guard:' + _jobs(old_guard)['promote-guard']),
                            ci_preflight._code(ci_preflight.PROMOTE_GUARD))

    def test_scalar_routes_still_refuse_pr_reachability_and_credentials(self):
        workflows = self.workflows()
        self.assertEqual(ci_preflight.runner_findings(workflows), [])
        for name, pins in EXPECTED_LIGHT_GKE_JOBS.items():
            for job in pins:
                for extra in ('    environment: production\n',
                              '    env:\n      KEY: ${{ secrets.DEPLOY_KEY }}\n',
                              '    permissions:\n      id-token: write\n'):
                    body = _jobs(workflows[name])[job]
                    before, after = '    steps:\n', extra + '    steps:\n'
                    if extra.startswith('    permissions:'):
                        permission = ci_preflight._job_block(body, 'permissions')
                        if permission:
                            before, after = '\n'.join(permission) + '\n', extra
                    elif extra.startswith('    env:') and ci_preflight._job_values(body, 'env'):
                        before, after = '    env:\n', extra
                    changed = in_job(workflows[name], job, before, after)
                    self.assertNotEqual(changed, workflows[name])
                    self.assertIn(f'{name} job {job} must not expose credentials '
                                  'on a pinned verification job',
                                  ci_preflight.runner_findings({**workflows, name: changed}))
            # PR reachability: a hosted workflow with a post-merge event may not also
            # run on pull_request, and a retired GKE route is still refused there.
            direct = workflows[name].replace('on:\n', 'on:\n  pull_request:\n', 1)
            self.assertNotEqual(direct, workflows[name])
            pr_finding = (f'{name} must not admit untrusted caller events to isolated release jobs'
                          if name in ci_preflight.RELEASE_JOB_RUNNERS else
                          f'{name} must split pull_request and post-merge events into separate workflows')
            self.assertIn(pr_finding,
                          ci_preflight.runner_findings({**workflows, name: direct}))
            first_job, first_runner = next(iter(pins.items()))
            retired = in_job(direct, first_job, runner_declaration(first_runner),
                             runner_declaration(GKE_2))
            self.assertIn(f'{name} is reachable from pull_request and must not contain GKE routing',
                          ci_preflight.runner_findings({**workflows, name: retired}))
            if 'workflow_call' in ci_preflight._events(workflows[name]):
                caller = ('on: pull_request\njobs:\n  call:\n'
                          f'    uses: ./.github/workflows/{name}\n')
                self.assertIn(pr_finding,
                              ci_preflight.runner_findings({**workflows, 'pr-caller.yml': caller}))

    def test_guard_permission_override_and_inherited_oidc_are_distinct(self):
        workflows = self.workflows()
        name, job = 'promote-baseline.yml', 'promote-guard'
        credential_finding = (f'{name} job {job} must not expose credentials '
                              'on a pinned verification job')
        self.assertNotIn(credential_finding, ci_preflight.runner_findings(workflows))
        self.assertEqual(ci_preflight.runner_findings(workflows), [])
        permission = '    permissions:\n      contents: read\n      pull-requests: read\n'
        for replacement in ('', '    permissions: write-all\n',
                            '    permissions:\n      id-token: write\n'):
            changed = in_job(workflows[name], job, permission, replacement)
            self.assertNotEqual(changed, workflows[name])
            # Dropping the job override inherits the workflow's id-token scope.
            self.assertIn(credential_finding,
                          ci_preflight.runner_findings({**workflows, name: changed}))

    def test_real_post_light_split_pins_three_and_one_instances(self):
        names = ('ci-post.yml', 'corpus-parity.yml')
        workflows = {name: (ROOT / '.github/workflows' / name).read_text() for name in names}
        calls = [value.removeprefix('./.github/workflows/')
                 for body in _jobs(workflows['ci-post.yml']).values()
                 for value in ci_preflight._job_values(body, 'uses')]
        # expectation corrected: native-live.yml and corpus-parity.yml twice -> corpus-parity.yml
        # once, because every CI round fits 15 minutes: ci-post keeps only the subset parity
        # call, and the native profiles and the full parity run in the lab's verify.
        self.assertCountEqual(calls, ['corpus-parity.yml'])
        # The light-job population: three inline ci-post jobs plus the called light
        # job (corpus-parity.yml's authz, 1 instance), all on the hosted x86 image.
        counts = {'ci-post.yml': 0, 'called': 0}
        for name in names:
            for job, runner in EXPECTED_LIGHT_GKE_JOBS[name].items():
                self.assertEqual(runner, HOSTED_X86)
                body = _jobs(workflows[name])[job]
                self.assertEqual(ci_preflight._job_values(body, 'runs-on', unquote=False), [runner])
                self.assertEqual(ci_preflight._matrix_rows(body), [{}])
                counts['ci-post.yml' if name == 'ci-post.yml' else 'called'] += (
                    1 if name == 'ci-post.yml' else calls.count(name))
        # expectation corrected: 7 and 5 -> 3 and 1, because the four leg aggregates
        # (build-release-gate, build-debug-gate, sanitizers-gate, kernel-only-gate) and
        # the native-live and full parity calls left ci-post.
        self.assertEqual(counts, {'ci-post.yml': 3, 'called': 1})
        self.assertEqual(ci_preflight._gke_cap_findings(workflows), [])
        # The per-label cap bounds retired GKE scale sets only: replicating a hosted
        # job past 8 instances is not a GKE cap finding. The GKE-label overflow
        # controls are test_cap_counts_scalar_and_mapping_instances_together and
        # the GkeRunnerPolicy cap tests, which build explicit retired-label fixtures.
        # expectation corrected: ('ci-post.yml', 2, 3) -> ('ci-post.yml', 6, 7), because
        # ci-post keeps three light jobs, not seven, so 6 and 7 authz replicas put its
        # light population at the 8/9 boundary.
        # expectation corrected: ('native-live.yml', 4, 5) -> ('corpus-parity.yml', 8, 9),
        # because corpus-parity.yml is the only workflow ci-post still calls (one instance).
        for name, boundary, overflow in (('ci-post.yml', 6, 7), ('corpus-parity.yml', 8, 9),
                                         ('ci-post.yml', 8, 9)):
            for replicas in (boundary, overflow):
                matrix = ('    strategy:\n      matrix:\n        replica: ['
                          + ', '.join(str(i) for i in range(replicas)) + ']\n')
                changed = in_job(workflows[name], 'authz', '    steps:\n',
                                 matrix + '    steps:\n')
                self.assertNotEqual(changed, workflows[name])
                self.assertEqual(ci_preflight._gke_cap_findings({**workflows, name: changed}), [])

    def test_cap_counts_scalar_and_mapping_instances_together(self):
        workflows = self.workflows()
        self.assertEqual(ci_preflight.runner_findings(workflows), [])
        for count in (7, 8):
            matrix = ('    strategy:\n      matrix:\n        replica: ['
                      + ', '.join(str(i) for i in range(count)) + ']\n')
            post = ('on: workflow_dispatch\njobs:\n  scalar:\n'
                    + runner_declaration(GKE_2) + matrix
                    + '    steps:\n      - run: git --version\n  mapping:\n'
                    + runner_declaration(f'group: gke-runners labels: {GKE_2}')
                    + '    steps:\n      - run: git --version\n')
            self.assertEqual(ci_preflight._gke_cap_findings({'ci-post.yml': post}),
                             [] if count == 7 else
                             [f'ci-post.yml GKE label {GKE_2} expands to 9 jobs; cap is 8'])


class GkeRunnerPolicy(unittest.TestCase):
    CALLER_CREDENTIALS = (
        ('inherited secrets', '    secrets: inherit\n'),
        ('mapped secrets', '    secrets:\n      DEPLOY_KEY: ${{ secrets.DEPLOY_KEY }}\n'),
        ('id-token write', '    permissions:\n      id-token: write\n'),
        ('id-token read', '    permissions:\n      id-token: read\n'),
        ('write-all', '    permissions: write-all\n'),
        ('environment', '    environment: release\n'),
    )

    def fixture(self, *, job='preflight', runner=GKE_8, extra='', matrix=''):
        return ('on: workflow_dispatch\njobs:\n' + f'  {job}:\n'
                + runner_declaration(runner) + extra + matrix
                + '    steps:\n      - run: git --version\n')

    def caller_fixture(self, extra=''):
        caller = ('on: workflow_dispatch\njobs:\n  parity:\n'
                  '    uses: ./.github/workflows/corpus-parity.yml\n' + extra)
        callee = self.fixture(job='corpus-parity-subset').replace(
            'on: workflow_dispatch',
            'on:\n  workflow_call:\n    secrets:\n      DEPLOY_KEY:\n        required: false')
        return {'ci-post.yml': caller, 'corpus-parity.yml': callee}

    def test_exact_hosted_route_is_accepted_and_the_retired_gke_route_is_not(self):
        # The pinned hosted image raises no routing finding; the same job on the
        # retired bare GKE scale set is refused at its exact pin.
        hosted = ci_preflight.runner_findings(
            {'ci-post.yml': self.fixture(runner=HOSTED_X86)})
        self.assertEqual([finding for finding in hosted
                          if ' must run on ' in finding or 'GKE' in finding], [])
        retired = ci_preflight.runner_findings({'ci-post.yml': self.fixture()})
        self.assertIn('ci-post.yml job preflight may use GKE routing only at its exact '
                      'pinned job and label', retired)
        self.assertIn('ci-post.yml job preflight must run on ubuntu-24.04', retired)

    def assert_gke_shape_refused(self, runner):
        findings = ci_preflight.runner_findings(
            {'ci-post.yml': self.fixture(runner=runner)})
        self.assertIn('ci-post.yml job preflight must use a bare scalar GKE scale-set name',
                      findings)
        self.assertIn('ci-post.yml job preflight must run on ubuntu-24.04',
                      findings)

    def test_gke_group_mapping_is_refused(self):
        for runner in (
                'group: gke-runners labels: gke-8cpu-16gb-amd64',
                '{group: gke-runners, labels: gke-8cpu-16gb-amd64}',
                '{labels: gke-8cpu-16gb-amd64}',
                '\n      labels: gke-8cpu-16gb-amd64'):
            with self.subTest(runner=runner):
                self.assert_gke_shape_refused(runner)

    def test_gke_single_label_array_is_refused(self):
        for runner in ('[gke-8cpu-16gb-amd64]', '["gke-8cpu-16gb-amd64"]'):
            with self.subTest(runner=runner):
                self.assert_gke_shape_refused(runner)

    def test_gke_self_hosted_array_is_refused(self):
        self.assert_gke_shape_refused('["self-hosted","gke-8cpu-16gb-amd64"]')

    def test_gke_expression_is_refused(self):
        for runner in ("${{ 'gke-8cpu-16gb-amd64' }}",
                       "${{ inputs.runner || 'gke-8cpu-16gb-amd64' }}"):
            with self.subTest(runner=runner):
                self.assert_gke_shape_refused(runner)

    def test_gke_wrong_case_is_refused(self):
        for runner in ('GKE-8CPU-16GB-AMD64', 'gKe-8cpu-16gb-amd64'):
            with self.subTest(runner=runner):
                self.assert_gke_shape_refused(runner)

    def test_gke_wrong_size_is_refused(self):
        findings = ci_preflight.runner_findings(
            {'ci-post.yml': self.fixture(runner='gke-16cpu-32gb-amd64')})
        self.assertIn('ci-post.yml job preflight may use GKE routing only at its exact pinned job and label',
                      findings)
        self.assertIn('ci-post.yml job preflight must run on ubuntu-24.04',
                      findings)

    def test_sized_jobs_refuse_default_labels(self):
        # ci-post's smoke legs replace its build-debug and build-arm shard jobs (every
        # CI round fits 15 minutes) and take over their retired default labels.
        for name, job, old in (
                ('gke-pr.yml', 'build-debug', GKE_16),
                ('gke-pr.yml', 'build-arm', 'gke-16cpu-32gb-arm64'),
                ('ci-post.yml', 'smoke', GKE_16),
                ('ci-post.yml', 'smoke-arm', 'gke-16cpu-32gb-arm64'),
                ('ci-post.yml', 'sanitizers', GKE_32)):
            with self.subTest(workflow=name, job=job):
                workflow = (ROOT / '.github/workflows' / name).read_text()
                pinned = EXPECTED_GKE_JOBS[name][job]
                changed = in_job(workflow, job, runner_declaration(pinned), runner_declaration(old))
                self.assertNotEqual(changed, workflow)
                self.assertIn(f'{name} job {job} must run on {pinned}',
                              ci_preflight.runner_findings({name: changed}))
                if name == 'gke-pr.yml':
                    self.assertIn(f'{name} job {job} must use {pinned}',
                                  gke_admit_workflow_findings(changed))

    def test_every_pinned_gke_job_requires_bare_scalar_runner(self):
        for name, pins in EXPECTED_GKE_JOBS.items():
            workflow = (ROOT / '.github/workflows' / name).read_text()
            for job, label in pins.items():
                if label == NATIVE_RUNNER:
                    continue  # The native matrix has its own exact-row controls.
                marker = re.search(
                    r'(?m)^    runs-on:[^\n]*(?:\n      (?:group|labels):[^\n]*)*\n',
                    _jobs(workflow)[job])
                self.assertIsNotNone(marker)
                bare = in_job(workflow, job, marker.group(), runner_declaration(label))
                prefix = f'{name} job {job} must run on '
                with self.subTest(workflow=name, job=job, runner=label):
                    self.assertEqual([
                        finding for finding in ci_preflight.runner_findings({name: bare})
                        if finding.startswith(prefix)
                    ], [])
                # A different image: the other architecture, an older release, or the
                # retired GKE scale set of the same architecture.
                wrong_image = (HOSTED_X86 if label == HOSTED_ARM else HOSTED_ARM)
                for runner in (
                        f'group: gke-runners labels: {label}',
                        f'{{group: gke-runners, labels: {label}}}',
                        f'{{labels: {label}}}',
                        f'[{label}]', f'["{label}"]',
                        f'["self-hosted","{label}"]',
                        f"${{{{ '{label}' }}}}",
                        f"${{{{ inputs.runner || '{label}' }}}}",
                        f"'{label}'", f'"{label}"',
                        label.upper(), wrong_image, 'ubuntu-22.04', 'ubuntu-latest',
                        GKE_8 if label == HOSTED_X86 else GKE_ARM):
                    with self.subTest(workflow=name, job=job, runner=runner):
                        changed = in_job(bare, job, runner_declaration(label),
                                         runner_declaration(runner))
                        self.assertNotEqual(changed, bare)
                        self.assertIn(prefix + label,
                                      ci_preflight.runner_findings({name: changed}))

    def test_pull_request_graph_refuses_wrong_case_gke_routes(self):
        runner = 'GKE-8CPU-16GB-AMD64'
        pr = self.fixture(runner=runner).replace('on: workflow_dispatch', 'on: pull_request')
        self.assertIn('ci.yml is reachable from pull_request and must not contain GKE routing',
                      ci_preflight.runner_findings({'ci.yml': pr}))
        caller = ('on: pull_request\njobs:\n  call:\n'
                  '    uses: ./.github/workflows/nested.yml\n')
        nested = ('on: workflow_call\njobs:\n  call:\n'
                  '    uses: ./.github/workflows/ci-post.yml\n')
        leaf = self.fixture(runner=runner).replace('on: workflow_dispatch', 'on: workflow_call')
        self.assertIn('ci-post.yml is reachable from pull_request and must not contain GKE routing',
                      ci_preflight.runner_findings(
                          {'ci.yml': caller, 'nested.yml': nested, 'ci-post.yml': leaf}))

    def test_wrong_case_gke_routes_cannot_hide_credentials(self):
        runner = 'GKE-8CPU-16GB-AMD64'
        workflow = self.fixture(runner=runner, extra='    environment: production\n')
        self.assertIn('ci-post.yml job preflight must not expose credentials on GKE',
                      ci_preflight.runner_findings({'ci-post.yml': workflow}))
        caller = ('on: workflow_dispatch\njobs:\n  parity:\n'
                  '    uses: ./.github/workflows/corpus-parity.yml\n'
                  '    secrets: inherit\n')
        callee = self.fixture(job='corpus-parity-subset', runner=runner).replace(
            'on: workflow_dispatch', 'on: workflow_call')
        self.assertIn('ci-post.yml job parity must not expose credentials on GKE',
                      ci_preflight.runner_findings(
                          {'ci-post.yml': caller, 'corpus-parity.yml': callee}))

    def test_gke_cap_cannot_split_a_scale_set_by_case(self):
        def matrix(count):
            return ('    strategy:\n      matrix:\n        shard: ['
                    + ', '.join(str(i) for i in range(1, count + 1)) + ']\n')

        post = self.fixture(runner='gke-8cpu-16gb-amd64', matrix=matrix(5))
        leaf = self.fixture(job='corpus-parity-subset', runner='GKE-8CPU-16GB-AMD64',
                            matrix=matrix(4)).replace(
                                'on: workflow_dispatch', 'on: workflow_call')
        post += '  parity:\n    uses: ./.github/workflows/corpus-parity.yml\n'
        self.assertIn('ci-post.yml GKE label gke-8cpu-16gb-amd64 expands to 9 jobs; cap is 8',
                      ci_preflight.runner_findings(
                          {'ci-post.yml': post, 'corpus-parity.yml': leaf}))

    def test_real_jobs_have_fixed_gke_routes_without_job_containers(self):
        for name, pins in EXPECTED_GKE_JOBS.items():
            jobs = _jobs((ROOT / '.github/workflows' / name).read_text())
            for job, runner in pins.items():
                with self.subTest(workflow=name, job=job):
                    body = jobs[job]
                    self.assertEqual(ci_preflight._job_values(body, 'runs-on'), [runner])
                    self.assertNotRegex(body, r'''(?m)^    ['"]?container['"]?\s*:''')
                    self.assertNotRegex(body, r'''(?m)^    ['"]?services['"]?\s*:''')
                    self.assertNotIn('      - name: Prepare the job container', body)

    def assert_original_apt_steps(self, body, dependencies):
        commands = [line for line in body.splitlines()
                    if re.search(r'\bapt-get\b', line)]
        expected = [] if dependencies is None else [
            '          sudo apt-get update',
            '          sudo DEBIAN_FRONTEND=noninteractive apt-get install -y ' + dependencies,
        ]
        self.assertEqual(commands, expected, 'apt-get lines must stay pinned')

    def test_apt_step_pin_refuses_single_line_and_chained_installs(self):
        workflow = (ROOT / '.github/workflows/ci-post.yml').read_text()
        self.assert_original_apt_steps(_jobs(workflow)['preflight'], 'shellcheck')
        for step in (
                '      - run: sudo apt-get install -y evil\n',
                '      - run: |\n          true && apt-get install -y evil\n'):
            with self.subTest(step=step):
                changed = in_job(workflow, 'preflight', '    steps:\n',
                                 '    steps:\n' + step)
                self.assertNotEqual(changed, workflow)
                with self.assertRaisesRegex(AssertionError, 'apt-get lines must stay pinned'):
                    self.assert_original_apt_steps(_jobs(changed)['preflight'], 'shellcheck')

    def test_real_gke_jobs_allow_original_sudo_apt_steps(self):
        packages = {
            'gke-pr.yml': {
                'preflight': 'shellcheck',
                'build': 'libeigen3-dev tzdata-legacy ccache',
                'build-debug': 'libeigen3-dev tzdata-legacy ccache',
                NATIVE_X86_JOB: None,
                # expectation corrected: 'libeigen3-dev tzdata-legacy ccache strace' ->
                # 'libeigen3-dev tzdata-legacy ccache', because the arm64 leg runs the fast
                # Debug smoke, which installs only the smoke dependencies.
                'build-arm': 'libeigen3-dev tzdata-legacy ccache',
                'corpus-parity-subset': 'libeigen3-dev ccache git-lfs',
            },
            # expectation corrected: preflight-slow, build, build-debug, build-arm and
            # kernel-only rows (strace, the kernel libcurl build packages) -> smoke,
            # smoke-arm and sanitizers rows without strace, because ci-post keeps only the
            # smoke legs (every CI round fits 15 minutes).
            'ci-post.yml': {
                'preflight': 'shellcheck',
                NATIVE_X86_JOB: None,
                'smoke': 'libeigen3-dev tzdata-legacy ccache',
                'smoke-arm': 'libeigen3-dev tzdata-legacy ccache',
                'sanitizers': 'libeigen3-dev tzdata-legacy ccache',
            },
            'corpus-parity.yml': {
                'corpus-parity': 'libeigen3-dev ccache git-lfs',
                'corpus-parity-subset': 'libeigen3-dev ccache git-lfs',
            },
            'native-live.yml': {
                'native-live': 'cmake ninja-build libeigen3-dev tzdata-legacy libsqlite3-dev libssl-dev zlib1g-dev ccache git-lfs strace',
                'native-live-shards': 'cmake ninja-build libeigen3-dev tzdata-legacy libsqlite3-dev libssl-dev zlib1g-dev ccache git-lfs strace',
            },
        }
        workflows = {path.name: path.read_text()
                     for path in sorted((ROOT / '.github/workflows').iterdir())
                     if path.suffix in ('.yml', '.yaml')}
        self.assertEqual(set(packages), set(EXPECTED_GKE_JOBS))
        for name, installs in packages.items():
            self.assertEqual(set(installs), set(EXPECTED_GKE_JOBS[name]))
            jobs = _jobs(workflows[name])
            for job, dependencies in installs.items():
                with self.subTest(workflow=name, job=job):
                    self.assert_original_apt_steps(jobs[job], dependencies)
        self.assertEqual(ci_preflight.runner_findings(workflows), [])

    def test_preflight_linter_constant_matches_real_post_step(self):
        workflow = (ROOT / '.github/workflows/ci-post.yml').read_text()
        linters = ci_preflight._step_named(
            ci_preflight._steps(_jobs(workflow)['preflight']),
            '      - name: Install workflow linters')
        self.assertTrue(linters)
        # This commit leaves the linter step byte-identical to main.
        self.assertEqual(ci_preflight._step_values(linters, 'run'),
                         [ci_preflight.PREFLIGHT_LINTER_RUN])

    def test_gke_jobs_refuse_paid_runner_reversion(self):
        for name, pins in EXPECTED_GKE_JOBS.items():
            for job, runner in pins.items():
                changed = self.fixture(job=job, runner='pf-linux-x64-16')
                with self.subTest(workflow=name, job=job):
                    findings = ci_preflight.runner_findings({name: changed})
                    self.assertIn(f'{name} job {job} must run on {runner}', findings)
                    self.assertIn(f'{name} must not use larger-runner labels; '
                                  'use the GCP fleet or hosted exceptions', findings)

    def test_gke_jobs_refuse_job_container_declarations(self):
        for name, pins in EXPECTED_GKE_JOBS.items():
            workflow = (ROOT / '.github/workflows' / name).read_text()
            for job in pins:
                for declaration in (
                        '    container:\n      image: ubuntu:24.04\n      options: --user root\n',
                        '    container: ubuntu:24.04\n',
                        '    container: {image: ubuntu:24.04}\n',
                        '    container: {}\n',
                        '    container:\n',
                        '    "container": ubuntu:24.04\n'):
                    with self.subTest(workflow=name, job=job, declaration=declaration):
                        changed = in_job(workflow, job, '    steps:\n',
                                         declaration + '    steps:\n')
                        self.assertNotEqual(changed, workflow)
                        self.assertIn(f'{name} job {job} must not declare a job container '
                                      'on a pinned verification job',
                                      ci_preflight.runner_findings({name: changed}))

    def test_gke_jobs_refuse_job_services_declarations(self):
        for name, pins in EXPECTED_GKE_JOBS.items():
            workflow = (ROOT / '.github/workflows' / name).read_text()
            for job in pins:
                for declaration in (
                        '    services:\n      cache:\n        image: redis:7\n',
                        '    services: {cache: {image: redis:7}}\n',
                        '    services: {}\n',
                        '    services:\n',
                        '    "services":\n      cache:\n        image: redis:7\n',
                        "    'services': {}\n"):
                    with self.subTest(workflow=name, job=job, declaration=declaration):
                        changed = in_job(workflow, job, '    steps:\n',
                                         declaration + '    steps:\n')
                        self.assertNotEqual(changed, workflow)
                        self.assertIn(f'{name} job {job} must not declare job services '
                                      'on a pinned verification job',
                                      ci_preflight.runner_findings({name: changed}))

    def test_gke_scale_sets_are_confined_to_exact_jobs(self):
        for name, job, runner in (
                ('extra.yml', 'preflight', GKE_8),
                ('ci-post.yml', 'unexpected', GKE_8),
                ('ci-post.yml', 'preflight', GKE_16),
                ('ci-post.yml', 'preflight',
                 'group: gke-runners labels: gke-8cpu-16gb-amd64'),
                ('ci-post.yml', 'preflight',
                 'group: other-runners labels: gke-8cpu-16gb-amd64')):
            with self.subTest(workflow=name, job=job, runner=runner):
                self.assertIn(f'{name} job {job} may use GKE routing only at its exact pinned job and label',
                              ci_preflight.runner_findings(
                                  {name: self.fixture(job=job, runner=runner)}))

    def test_pull_request_graph_refuses_gke_routes(self):
        for runner in (GKE_8, 'group: gke-runners labels: gke-8cpu-16gb-amd64',
                       'group: gke-runners labels: linux'):
            pr = self.fixture(runner=runner).replace('on: workflow_dispatch', 'on: pull_request')
            with self.subTest(runner=runner, route='direct'):
                self.assertIn('ci.yml is reachable from pull_request and must not contain GKE routing',
                              ci_preflight.runner_findings({'ci.yml': pr}))
            caller = ('on: pull_request\njobs:\n  call:\n'
                      '    uses: ./.github/workflows/nested.yml\n')
            nested = ('on: workflow_call\njobs:\n  call:\n'
                      '    uses: ./.github/workflows/ci-post.yml\n')
            leaf = self.fixture(runner=runner).replace('on: workflow_dispatch', 'on: workflow_call')
            with self.subTest(runner=runner, route='nested'):
                self.assertIn('ci-post.yml is reachable from pull_request and must not contain GKE routing',
                              ci_preflight.runner_findings(
                                  {'ci.yml': caller, 'nested.yml': nested, 'ci-post.yml': leaf}))

    def test_gke_credentials_are_refused_including_inherited_context(self):
        finding = 'ci-post.yml job preflight must not expose credentials on GKE'
        for extra in (
                '    env:\n      KEY: ${{ secrets.DEPLOY_KEY }}\n',
                "    env:\n      KEY: ${{ secrets['DEPLOY_KEY'] }}\n",
                '    env:\n      KEY: ${{ secrets[inputs.key] }}\n',
                '    permissions:\n      id-token: write\n',
                '    permissions:\n      id-token: read\n',
                '    permissions: write-all\n',
                '    environment: production\n',
                '    secrets: inherit\n'):
            with self.subTest(context='job', extra=extra):
                self.assertIn(finding, ci_preflight.runner_findings(
                    {'ci-post.yml': self.fixture(extra=extra)}))
        for context in ('env:\n  KEY: ${{ secrets.DEPLOY_KEY }}\n',
                        'permissions:\n  id-token: write\n'):
            workflow = self.fixture().replace('jobs:\n', context + 'jobs:\n', 1)
            with self.subTest(context=context):
                self.assertIn(finding, ci_preflight.runner_findings({'ci-post.yml': workflow}))
        for token in ('secrets.GITHUB_TOKEN', "secrets['GITHUB_TOKEN']", 'github.token'):
            workflow = self.fixture(extra=f'    env:\n      GH_TOKEN: ${{{{ {token} }}}}\n')
            self.assertNotIn(finding, ci_preflight.runner_findings({'ci-post.yml': workflow}))

    def test_gke_reusable_callers_refuse_credentials(self):
        for mutation, extra in self.CALLER_CREDENTIALS:
            workflows = self.caller_fixture(extra)
            body = _jobs(workflows['ci-post.yml'])['parity']
            with self.subTest(mutation=mutation):
                self.assertEqual(ci_preflight._job_values(body, 'runs-on'), [])
                self.assertEqual(ci_preflight._job_values(body, 'uses'),
                                 ['./.github/workflows/corpus-parity.yml'])
                self.assertIn('ci-post.yml job parity must not expose credentials on GKE',
                              ci_preflight.runner_findings(workflows))

    def test_gke_reusable_callers_accept_read_only_contents_without_secrets(self):
        finding = 'ci-post.yml job parity must not expose credentials on GKE'
        for extra in ('', '    permissions:\n      contents: read\n'):
            workflows = self.caller_fixture(extra)
            with self.subTest(extra=extra):
                self.assertEqual(ci_preflight._job_values(
                    _jobs(workflows['ci-post.yml'])['parity'], 'secrets'), [])
                self.assertNotIn(finding, ci_preflight.runner_findings(workflows))

    def test_gke_reusable_callers_refuse_credentials_through_nested_calls(self):
        workflows = self.caller_fixture()
        workflows['ci-post.yml'] = workflows['ci-post.yml'].replace(
            'uses: ./.github/workflows/corpus-parity.yml',
            'uses: ./.github/workflows/relay.yml')
        workflows['relay.yml'] = (
            'on: workflow_call\njobs:\n  forward:\n'
            '    uses: ./.github/workflows/corpus-parity.yml\n')
        for name, job, callee in (('ci-post.yml', 'parity', 'relay.yml'),
                                   ('relay.yml', 'forward', 'corpus-parity.yml')):
            before = f'    uses: ./.github/workflows/{callee}\n'
            changed = in_job(workflows[name], job, before, before + '    secrets: inherit\n')
            with self.subTest(workflow=name, job=job):
                self.assertNotEqual(changed, workflows[name])
                self.assertIn(f'{name} job {job} must not expose credentials on GKE',
                              ci_preflight.runner_findings({**workflows, name: changed}))

    def test_gke_reusable_caller_rule_is_not_limited_to_post_ci(self):
        graph = self.caller_fixture('    secrets: inherit\n')
        workflows = {'dispatch.yml': graph['ci-post.yml'],
                     'corpus-parity.yml': graph['corpus-parity.yml']}
        self.assertIn('dispatch.yml job parity must not expose credentials on GKE',
                      ci_preflight.runner_findings(workflows))

    def test_gke_reusable_caller_rule_does_not_flag_hosted_callees(self):
        caller = self.caller_fixture('    secrets: inherit\n')['ci-post.yml'].replace(
            'uses: ./.github/workflows/corpus-parity.yml',
            'uses: ./.github/workflows/hosted.yml')
        hosted = ('on: workflow_call\njobs:\n  inspect:\n'
                  '    runs-on: ubuntu-24.04\n    steps:\n      - run: git --version\n')
        self.assertNotIn('dispatch.yml job parity must not expose credentials on GKE',
                         ci_preflight.runner_findings(
                             {'dispatch.yml': caller, 'hosted.yml': hosted}))

    def test_real_hosted_reusable_callers_refuse_credentials(self):
        workflows = {path.name: path.read_text()
                     for path in sorted((ROOT / '.github/workflows').iterdir())
                     if path.suffix in ('.yml', '.yaml')}
        self.assertEqual(ci_preflight.runner_findings(workflows), [])
        # The one key that its call may hand on has a test of its own.
        post = ci_preflight.without_corpus_key('ci-post.yml', workflows['ci-post.yml'])
        # Every CI round fits 15 minutes: the native-live and full parity calls left
        # ci-post (the lab's verify runs those profiles), so its one real reusable
        # caller is the subset parity call.
        self.assertEqual([job for job, body in _jobs(post).items()
                          if ci_preflight._job_values(body, 'uses')], ['corpus-parity-subset'])
        for job, callee in (('corpus-parity-subset', 'corpus-parity.yml'),):
            body = _jobs(post)[job]
            self.assertEqual(ci_preflight._job_values(body, 'runs-on'), [])
            self.assertEqual(ci_preflight._job_values(body, 'uses'),
                             [f'./.github/workflows/{callee}'])
            self.assertEqual(ci_preflight._job_values(body, 'secrets'), [])
            before = f'    uses: ./.github/workflows/{callee}\n'
            for mutation, extra in self.CALLER_CREDENTIALS:
                if mutation == 'id-token read':
                    continue  # Reading the OIDC scope mints nothing on a hosted callee.
                changed = in_job(post, job, before, before + extra)
                with self.subTest(job=job, mutation=mutation):
                    self.assertNotEqual(changed, post)
                    # The callees are hosted now, so the hosted rule applies: a call
                    # that carries credentials must be proven to stay hosted.
                    self.assertIn(f'ci-post.yml job {job} must prove credential-bearing '
                                  'reusable workflow calls stay hosted',
                                  ci_preflight.runner_findings(
                                      {**workflows, 'ci-post.yml': changed}))

    def test_gke_cap_expands_axes_and_reusable_calls(self):
        def graph(count):
            post = ('on: workflow_dispatch\njobs:\n  parity:\n'
                    '    uses: ./.github/workflows/corpus-parity.yml\n')
            matrix = ('    strategy:\n      matrix:\n'
                      '        profile: [one]\n        shard: ['
                      + ', '.join(str(i) for i in range(1, count + 1)) + ']\n')
            callee = self.fixture(job='corpus-parity-subset', matrix=matrix).replace(
                'on: workflow_dispatch', 'on: workflow_call')
            return {'ci-post.yml': post, 'corpus-parity.yml': callee}

        prefix = 'ci-post.yml GKE label gke-8cpu-16gb-amd64 expands to '
        self.assertEqual([finding for finding in ci_preflight.runner_findings(graph(8))
                          if finding.startswith(prefix)], [])
        self.assertIn(prefix + '9 jobs; cap is 8',
                      ci_preflight.runner_findings(graph(9)))
        # Calls are instances: calling the same reusable workflow twice doubles its rows.
        twice = graph(5)
        twice['ci-post.yml'] += ('  parity-again:\n'
                                 '    uses: ./.github/workflows/corpus-parity.yml\n')
        self.assertIn(prefix + '10 jobs; cap is 8', ci_preflight.runner_findings(twice))

    def test_gke_cap_expands_include_exclude_and_caller_mode(self):
        post = ('on: workflow_dispatch\njobs:\n'
                '  full:\n    uses: ./.github/workflows/corpus-parity.yml\n'
                '    with:\n      mode: full\n'
                '  subset:\n    uses: ./.github/workflows/corpus-parity.yml\n'
                '    with:\n      mode: subset\n')
        matrix = ('    strategy:\n      matrix:\n        shard: [1, 2, 3, 4, 5, 6, 7, 8]\n'
                  '        exclude:\n          - shard: 8\n'
                  '        include:\n          - shard: 9\n')
        leaf = self.fixture(job='corpus-parity-subset', matrix=matrix,
                            extra="    if: inputs.mode == 'subset'\n").replace(
                                'on: workflow_dispatch', 'on: workflow_call')
        prefix = 'ci-post.yml GKE label gke-8cpu-16gb-amd64 expands to '
        bounded = ci_preflight.runner_findings({'ci-post.yml': post, 'corpus-parity.yml': leaf})
        self.assertEqual([finding for finding in bounded if finding.startswith(prefix)], [])
        leaf = leaf.replace('          - shard: 9\n',
                            '          - shard: 9\n          - shard: 10\n')
        self.assertIn(prefix + '9 jobs; cap is 8',
                      ci_preflight.runner_findings({'ci-post.yml': post, 'corpus-parity.yml': leaf}))

    def test_gke_cap_refuses_unreadable_matrix(self):
        workflow = self.fixture(matrix='    strategy:\n      matrix: ${{ inputs.matrix }}\n')
        self.assertIn('ci-post.yml job preflight must use a readable static matrix for the GKE cap',
                      ci_preflight.runner_findings({'ci-post.yml': workflow}))

    def test_gke_cap_does_not_prune_dynamic_caller_inputs(self):
        post = ('on: workflow_dispatch\njobs:\n  parity:\n'
                '    uses: ./.github/workflows/corpus-parity.yml\n'
                '    with:\n      mode: ${{ inputs.mode }}\n')
        matrix = ('    strategy:\n      matrix:\n'
                  '        shard: [1, 2, 3, 4, 5, 6, 7, 8, 9]\n')
        leaf = self.fixture(job='corpus-parity-subset', matrix=matrix,
                            extra="    if: inputs.mode == 'subset'\n").replace(
                                'on: workflow_dispatch', 'on: workflow_call')
        self.assertIn('ci-post.yml GKE label gke-8cpu-16gb-amd64 expands to 9 jobs; cap is 8',
                      ci_preflight.runner_findings({'ci-post.yml': post, 'corpus-parity.yml': leaf}))

    def test_gke_cap_multiplies_caller_matrices(self):
        post = ('on: workflow_dispatch\njobs:\n  parity:\n'
                '    strategy:\n      matrix:\n        replica: [1, 2, 3]\n'
                '    uses: ./.github/workflows/corpus-parity.yml\n')
        leaf = self.fixture(
            job='corpus-parity-subset',
            matrix='    strategy:\n      matrix:\n        shard: [1, 2, 3]\n').replace(
                'on: workflow_dispatch', 'on: workflow_call')
        self.assertIn('ci-post.yml GKE label gke-8cpu-16gb-amd64 expands to 9 jobs; cap is 8',
                      ci_preflight.runner_findings({'ci-post.yml': post, 'corpus-parity.yml': leaf}))


class PostFleetRunnerPolicy(unittest.TestCase):
    def post_workflows(self):
        return {path.name: path.read_text()
                for path in sorted((ROOT / '.github/workflows').iterdir())
                if path.suffix in ('.yml', '.yaml')}

    def test_real_post_jobs_use_exact_post_fleet(self):
        for name, job, profile in POST_FLEET_CASES:
            with self.subTest(workflow=name, job=job, profile=profile):
                body = _jobs((ROOT / '.github/workflows' / name).read_text())[job]
                self.assertEqual(ci_preflight._job_values(body, 'runs-on', unquote=False),
                                 [EXPECTED_GKE_JOBS[name][job]])
                if job == 'native-live':
                    self.assertIn(f'          - profile: {profile}\n', body)

    def test_checker_accepts_post_fleet_at_every_migrated_job(self):
        self.assertEqual(ci_preflight.runner_findings(self.post_workflows()), [])

    def test_no_workflow_contains_paid_runner_labels(self):
        paid = re.compile(r'(?<![\w.-])(?:pf-linux-(?:x64|arm64)-\d+'
                          r'|[\w.-]+-(?:larger|xlarge|large))(?![\w.-])')
        paths = sorted(path for path in (ROOT / '.github/workflows').iterdir()
                       if path.suffix in ('.yml', '.yaml'))
        self.assertTrue(paths, 'the workflow inventory must not be empty')
        for path in paths:
            with self.subTest(workflow=path.name):
                self.assertIsNone(paid.search(path.read_text()), path.name)

    def test_paid_runner_labels_have_no_pinned_job_exemptions(self):
        workflows = self.post_workflows()
        for name, job, profile in POST_FLEET_CASES:
            for label in PAID_RUNNER_LABELS:
                with self.subTest(workflow=name, job=job, profile=profile, label=label):
                    runner = EXPECTED_GKE_JOBS[name][job]
                    changed = in_job(workflows[name], job, runner_declaration(runner),
                                     f'    runs-on: {label}\n')
                    self.assertNotEqual(changed, workflows[name])
                    findings = ci_preflight.runner_findings({**workflows, name: changed})
                    self.assertIn(f'{name} must not use larger-runner labels; '
                                  'use the GCP fleet or hosted exceptions', findings)
                    self.assertIn(f'{name} job {job} must run on {runner}', findings)

    def test_paid_runner_labels_are_refused_at_arbitrary_jobs(self):
        for label in PAID_RUNNER_LABELS:
            with self.subTest(label=label):
                workflow = ('on: workflow_dispatch\njobs:\n  inspect:\n'
                            f'    runs-on: {label}\n    steps:\n      - run: "true"\n')
                findings = ci_preflight.runner_findings({'unlisted.yml': workflow})
                self.assertIn('unlisted.yml must not use larger-runner labels; '
                              'use the GCP fleet or hosted exceptions', findings)
                self.assertIn(f'unlisted.yml job inspect must run on {POST_RUNNER}', findings)

    def test_post_jobs_refuse_other_fleets_scalars_and_reordered_labels(self):
        workflows = self.post_workflows()
        for name, job, profile in POST_FLEET_CASES:
            expected = EXPECTED_GKE_JOBS[name][job]
            for runner in (LEGACY_PR_RUNNER, GKE_2, GKP_2, RELEASE_RUNNER, *RETIRED_VM_LABELS,
                           *(f'["{label}","self-hosted"]' for label in RETIRED_VM_LABELS),
                           *(f'["self-hosted","{label}","extra"]' for label in RETIRED_VM_LABELS),
                           'ubuntu-22.04', 'ubuntu-latest',
                           "'" + expected + "'", json.dumps(expected)):
                with self.subTest(workflow=name, job=job, profile=profile, runner=runner):
                    changed = in_job(workflows[name], job, runner_declaration(expected),
                                     f'    runs-on: {runner}\n')
                    self.assertNotEqual(changed, workflows[name])
                    self.assertIn(f'{name} job {job} must run on {expected}',
                                  ci_preflight.runner_findings({**workflows, name: changed}))
            for declaration in ('    environment: production\n',
                                '    env:\n      API_KEY: ${{ secrets.DEPLOY_KEY }}\n'):
                with self.subTest(workflow=name, job=job, profile=profile, credentials=declaration):
                    before, after = '    steps:\n', declaration + '    steps:\n'
                    # Only a job-level env is extended: the smoke jobs carry step-level env
                    # alone, and '    env:\n' would match inside a step's '        env:\n'.
                    if (declaration.startswith('    env:')
                            and ci_preflight._job_values(_jobs(workflows[name])[job], 'env')):
                        before, after = '    env:\n', declaration
                    changed = in_job(workflows[name], job, before, after)
                    # On the exact pin a credential-bearing verification job is refused as such.
                    self.assertIn(f'{name} job {job} must not expose credentials '
                                  'on a pinned verification job',
                                  ci_preflight.runner_findings({**workflows, name: changed}))
                    # Off the pin it is refused twice: wrong image and credentials off hosted.
                    changed = in_job(changed, job, runner_declaration(expected),
                                     '    runs-on: ubuntu-22.04\n')
                    findings = ci_preflight.runner_findings({**workflows, name: changed})
                    self.assertIn(f'{name} job {job} must run on {expected}', findings)
                    self.assertIn(f'{name} job {job} must keep production credentials '
                                  'on a hosted standard runner', findings)

    def test_post_fleet_docs_match_runner_policy(self):
        docs = (ROOT / 'docs/ci.md').read_text()
        # The test-owned job catalog defines the protected label inventory.
        tables = re.findall(
            r"^\| Workflow \| Events/callers \| Inline jobs' `runs-on` \|\n"
            r'\| --- \| --- \| --- \|\n((?:\|[^\n]+\|\n)+)',
            docs, re.MULTILINE)
        self.assertEqual(len(tables), 1, 'one documented runner table')
        rows = re.findall(r'^\| `([^`]+)` \|[^|\n]*\|([^|\n]*)\|$',
                          tables[0], re.MULTILINE)
        for name, jobs in EXPECTED_GKP_JOBS.items():
            cells = [cell for workflow, cell in rows if workflow == name]
            self.assertEqual(len(cells), 1, f'{name} documented runner row')
            labels = set() if name == 'release.yml' else set(jobs.values())
            self.assertEqual(set(re.findall(r'`(gkp-[^`]+)`', cells[0])), labels,
                             f'{name} documented protected runner inventory')
        requirements = (
            'Release also uses hosted runners; neither runner-group mirror needs a release entry.\n'
            'The two native-live sanitizer profiles use an exact runner matrix with both rows on `ubuntu-24.04`. '
            'No job routes by event.',
            "Hosted `ubuntu-24.04` runs the PR `authz`, admission, `legs` and `result` jobs, `docs.yml`'s `build`, "
            'and every light, aggregate and proof job of the migrated workflows. '
            'These jobs need no VM-only tools, mounts or caches.',
            'Preflight refuses any `gke-*` or `gkp-*` label in a pull_request-reachable workflow and any migrated job '
            'off its pinned hosted label; the old per-label GKE cap check stays only as a refusal.',
            'The amd64 post smoke legs use the hosted `ubuntu-24.04` image and the two arm64 post smoke legs use\n'
            '`ubuntu-24.04-arm`; each runs directly on that image.',
            'Hosted pins cover every PR and post job outside `release.yml`; the existing hosted release cell keeps `ubuntu-22.04-arm`.',
            '`native-live.yml` runs four `native` shards on `ubuntu-24.04`;\n'
            '`live-sanitizers` and `live-tsan` each build once on `ubuntu-24.04`, selected by the exact `matrix.runner` include rows.',
            "paid 16-core runners' medians over five runs were 1815, 1812, 1770, 2050",
            'The post smoke legs, the sanitizer smoke, preflight and the parity subset use the pinned hosted images; '
            'the aggregate uses the hosted x86 image. '
            "Promotion's `promote-guard` and docs-post/probe `authz` each use one "
            '`ubuntu-24.04` instance in separate roots; their image must include `gh` for permission lookups.',
            '| `ci-post.yml` | Push to `main`, 01:30 UTC schedule, dispatch | '
            'All jobs hosted: x86 `ubuntu-24.04` for the three light jobs, native x86 Release `build-x86-gcc133`, '
            'preflight, the amd64 smoke and the sanitizer smoke; arm64 `ubuntu-24.04-arm` for the arm64 smoke |',
            '| `native-live.yml` | Dispatch | '
            '`authz`, both aggregates and the native shards: `ubuntu-24.04`; '
            '`matrix.runner`: live-sanitizers and live-tsan both `ubuntu-24.04` |',
            'Pinned verification jobs carry no deployment secrets, effective id-token permissions or environment '
            'and declare no job container or services; '
            'pull_request workflows cannot name `gke-*` or `gkp-*` routing. '
            'All current workflow jobs use hosted images and need no runner-group entry. '
            'The exact legacy isolated and hosted-matrix release forms remain admitted for rollback; '
            'restoring a protected route also requires its live group membership and committed mirror entry.',
            'Retired GCP main/post labels and paid larger-runner labels remain refused.',
            '`smoke-arm`; `sanitizers` is one more smoke leg, '
            'all on the pinned hosted images.',
            '`HOSTED_JOB_RUNNERS` pins the hosted x86 and arm64 jobs and the native profile runner matrix; `GKP_JOB_RUNNERS` separately '
            'pins the protected release jobs and sizes. Every pinned job runs directly on its hosted image. PR checks are',
            '`build`, `build-debug`, `corpus-parity-subset`, `legs` and `result` in `gke-pr.yml`.',
            '`build`, `build-debug`, `build-arm`, `corpus-parity-subset`, `legs` and `result` in `gke-pr.yml`.',
            'Both matrices keep `fail-fast: false` and build pinned WebSocket curl cold.',
            '| `gke-pr / admit` | Hosted admission and main-tree rule check | Hosted admission and main-tree rule check | Not triggered |',
            'Every paid larger-runner label is refused in every workflow, including pinned jobs;',
        )
        for required in requirements:
            with self.subTest(required=required):
                self.assertIn(required, docs)

    def test_post_fleet_docs_refuse_same_size_wrong_protected_runner(self):
        docs = (ROOT / 'docs/ci.md').read_text()
        # The current release row is hosted. Reintroducing a protected runner
        # must still break the same documented-inventory assertion.
        rows = [line for line in docs.splitlines()
                if line.startswith('| `release.yml` |')]
        self.assertEqual(len(rows), 1)
        # expectation corrected: 1 -> 0, because the hosted release table has
        # no protected runner; injecting one below must fail the same target.
        self.assertEqual(rows[0].count(f'`{GKP_OD_PREBUILT}`'), 0)
        changed = docs.replace(rows[0], rows[0].replace(
            '`ubuntu-24.04`', f'`{GKP_OD_PREBUILT}`', 1), 1)
        self.assertNotEqual(changed, docs)
        self.assertEqual(len(changed.splitlines()), len(docs.splitlines()))
        with mock.patch.object(Path, 'read_text', return_value=changed) as read_doc:
            with self.assertRaisesRegex(
                    AssertionError, r'release\.yml documented protected runner inventory'):
                self.test_post_fleet_docs_match_runner_policy()
        read_doc.assert_called_once_with()


# ci-post's smoke legs (every CI round fits 15 minutes): each job's hosted pin.
POST_SMOKE_CASES = (('smoke', HOSTED_X86), ('smoke-arm', HOSTED_ARM), ('sanitizers', HOSTED_X86))
# The retired GKE sizes the shard jobs used before the hosted pins stay negative fixtures.
RETIRED_SHARD_LABELS = (GKE_ONDEMAND_32, GKE_16_128, GKE_ONDEMAND_32_256, GKE_16)


class PostSmokePolicy(unittest.TestCase):
    """ci-post keeps smoke legs only: every CI round fits 15 minutes, so each leg
    builds the PR smoke target and runs the whole fast label, and the full
    profiles run in the lab's verify. Runner pins use explicit one-job inputs;
    the command, option and error policies mutate the real workflow."""

    def smoke_workflow(self, job, label):
        return ('on: workflow_dispatch\njobs:\n'
                f'  {job}:\n' + runner_declaration(label) + '    steps:\n'
                "      - run: ctest --test-dir build -L '^fast$' --no-tests=error\n")

    def post(self):
        return (ROOT / '.github/workflows/ci-post.yml').read_text()

    def post_findings(self, workflow):
        return ci_preflight.pipeline_workflow_findings(workflow, 'ci-post.yml', pr=False)

    def test_smoke_labels_have_exact_post_job_exceptions(self):
        for job, label in POST_SMOKE_CASES:
            with self.subTest(job=job):
                post = self.smoke_workflow(job, label)
                self.assertEqual(ci_preflight.workflow_fleet_findings({'ci-post.yml': post}), [])
                # A pull_request-reachable copy may not select a retired GKE size; there
                # the hosted pin is the PR image, the arm64 exception being post-only.
                pr = post.replace('on: workflow_dispatch', 'on: pull_request', 1)
                self.assertNotEqual(pr, post)
                self.assertNotIn('ci-post.yml is reachable from pull_request and must '
                                 'not contain GKE routing',
                                 ci_preflight.runner_findings({'ci-post.yml': pr}))
                for retired in RETIRED_SHARD_LABELS:
                    pr_retired = in_job(pr, job, runner_declaration(label),
                                        runner_declaration(retired))
                    findings = ci_preflight.runner_findings({'ci-post.yml': pr_retired})
                    self.assertIn(f'ci-post.yml job {job} must run on {PR_RUNNER}', findings)
                    self.assertIn('ci-post.yml is reachable from pull_request and must '
                                  'not contain GKE routing', findings)
                for wrong in sorted({LEGACY_PR_RUNNER, GKP_2, RELEASE_RUNNER, 'ubuntu-latest',
                                     'ubuntu-22.04', HOSTED_X86, HOSTED_ARM, *RETIRED_SHARD_LABELS,
                                     'pf-linux-x64-16', 'pf-linux-x64-32', 'pf-linux-x64-64'}
                                    - {label}):
                    changed = in_job(post, job, runner_declaration(label), runner_declaration(wrong))
                    self.assertNotEqual(changed, post)
                    self.assertIn(f'ci-post.yml job {job} must run on {label}',
                                  ci_preflight.runner_findings({'ci-post.yml': changed}))

    def test_all_three_x64_labels_are_refused_outside_the_exact_jobs(self):
        for label in ('pf-linux-x64-16', 'pf-linux-x64-32', 'pf-linux-x64-64'):
            for name, job in (('ci-post.yml', 'preflight'), ('ci.yml', 'build'),
                              ('unlisted.yml', 'build')):
                with self.subTest(label=label, workflow=name, job=job):
                    workflow = self.smoke_workflow(job, label)
                    self.assertIn(f'{name} must not use larger-runner labels; '
                                  'use the GCP fleet or hosted exceptions',
                                  ci_preflight.runner_findings({name: workflow}))
        # A workflow-level reference alone is refused: a job on its hosted pin does
        # not make a paid label elsewhere in the file an exception.
        finding = ('ci-post.yml must not use larger-runner labels; '
                   'use the GCP fleet or hosted exceptions')
        post = self.smoke_workflow('smoke', HOSTED_X86)
        self.assertNotIn(finding, ci_preflight.runner_findings({'ci-post.yml': post}))
        changed = post.replace('jobs:\n', 'env:\n  OTHER_RUNNER: pf-linux-x64-16\njobs:\n', 1)
        self.assertNotEqual(changed, post)
        self.assertIn(finding, ci_preflight.runner_findings({'ci-post.yml': changed}))

    def test_smoke_hosted_jobs_refuse_legacy_fleet_metadata(self):
        for job, label in POST_SMOKE_CASES:
            post = self.smoke_workflow(job, label)
            for scope in ('job', 'workflow'):
                with self.subTest(job=job, scope=scope):
                    changed = (post.replace('    steps:\n',
                               f"    env:\n      PF_CI_LABELS: '{POST_RUNNER}'\n    steps:\n", 1)
                               if scope == 'job' else post.replace('jobs:\n',
                               f"env:\n  PF_CI_LABELS: '{POST_RUNNER}'\njobs:\n", 1))
                    self.assertNotEqual(changed, post)
                    self.assertIn(f'ci-post.yml job {job} must not set PF_CI_LABELS '
                                  'on a pinned verification job',
                                  ci_preflight.runner_findings({'ci-post.yml': changed}))

    def test_smoke_legs_run_the_pinned_smoke_command(self):
        post = self.post()
        self.assertEqual(self.post_findings(post), [])
        name = '      - name: Verify ${{ matrix.build_type }} smoke'
        amd64, arm64 = (ci_preflight._step_named(ci_preflight._steps(_jobs(post)[job]), name)
                        for job in ('smoke', 'smoke-arm'))
        # Both platforms run the one pinned smoke step. Its if is
        # test_verification_steps_cannot_skip_their_home_events' target.
        self.assertNotEqual(amd64, '')
        self.assertEqual(arm64, amd64)
        for job in ('smoke', 'smoke-arm'):
            finding = (f'{job} must build pineforge_pr_smoke and run the whole fast label '
                       'for its matrix build type')
            for before, after in (
                    # The matrix build type configures the leg.
                    ('-DCMAKE_BUILD_TYPE="$BUILD_TYPE"', '-DCMAKE_BUILD_TYPE=Release'),
                    ('          BUILD_TYPE: ${{ matrix.build_type }}\n',
                     '          BUILD_TYPE: Debug\n'),
                    ('          BUILD_TYPE: ${{ matrix.build_type }}\n',
                     '          BUILD_TYPE: ${{ matrix.build_type }}\n          CTEST_PARALLEL_LEVEL: "1"\n'),
                    # The PR smoke target and the whole fast label, failing when it selects nothing.
                    ('--target pineforge_pr_smoke', '--target pineforge'),
                    ('-DPINEFORGE_BUILD_TESTS=ON', '-DPINEFORGE_BUILD_TESTS=OFF'),
                    ("-L '^fast$'", "-L '^fast$' -E '^test_native'"),
                    (' --no-tests=error', ''),
                    # No second population or full profile beside it in the same job.
                    ('    steps:\n', "    steps:\n      - run: ctest --test-dir build -L '^slow$'\n"),
                    ('    steps:\n', '    steps:\n      - run: python3 scripts/ci_verify.py release '
                                   '--build-dir build --jobs "$(getconf _NPROCESSORS_ONLN)"\n')):
                with self.subTest(job=job, before=before, after=after):
                    changed = in_job(post, job, before, after)
                    self.assertNotEqual(changed, post)
                    self.assertIn(finding, self.post_findings(changed))

    def test_sanitizer_smoke_keeps_its_flags_and_run_options(self):
        post = self.post()
        self.assertEqual(self.post_findings(post), [])
        finding = ("sanitizers must run the ASan and UBSan smoke with the full profile's "
                   'flags and run options')
        # The step's if is test_verification_steps_cannot_skip_their_home_events' target.
        for before, after in (
                # The full sanitizers profile's build flags.
                ('-DPINEFORGE_ENABLE_SANITIZERS=ON', '-DPINEFORGE_ENABLE_SANITIZERS=OFF'),
                ('-DCMAKE_CXX_FLAGS_DEBUG=-g1', '-DCMAKE_CXX_FLAGS_DEBUG=-g'),
                ('-B build-asan -DCMAKE_BUILD_TYPE=Debug', '-B build-asan -DCMAKE_BUILD_TYPE=Release'),
                # The PR smoke target and the whole fast label.
                ('--target pineforge_pr_smoke', '--target pineforge'),
                (' --no-tests=error', ''),
                # Its run options: leaks found, the first error fatal, stack traces printed.
                ('detect_leaks=1', 'detect_leaks=0'),
                (':abort_on_error=1', ''),
                ('print_stacktrace=1:halt_on_error=1', 'print_stacktrace=1:halt_on_error=0'),
                ('          ASAN_OPTIONS: detect_leaks=1:halt_on_error=1:abort_on_error=1\n', ''),
                ('          UBSAN_OPTIONS: print_stacktrace=1:halt_on_error=1\n', ''),
                # No second population or full profile beside it in the same job.
                ('    steps:\n', "    steps:\n      - run: ctest --test-dir build-asan -L '^slow$'\n"),
                ('    steps:\n', '    steps:\n      - run: python3 scripts/ci_verify.py sanitizers '
                               '--build-dir build-asan --jobs "$(getconf _NPROCESSORS_ONLN)"\n')):
            with self.subTest(before=before, after=after):
                changed = in_job(post, 'sanitizers', before, after)
                self.assertNotEqual(changed, post)
                self.assertIn(finding, self.post_findings(changed))

    def test_smoke_legs_must_not_continue_on_error(self):
        post = self.post()
        self.assertEqual(self.post_findings(post), [])
        for job, step in (('smoke', 'Verify ${{ matrix.build_type }} smoke'),
                          ('smoke-arm', 'Verify ${{ matrix.build_type }} smoke'),
                          ('sanitizers', 'Verify the sanitizer smoke')):
            name = f'      - name: {step}\n'
            for before, after in (
                    ('    steps:\n', '    continue-on-error: true\n    steps:\n'),
                    ('    steps:\n', "    continue-on-error: ${{ github.event_name == 'schedule' }}\n"
                                   '    steps:\n'),
                    ('    steps:\n', '    "continue-on-error": true\n    steps:\n'),
                    (name, name + '        continue-on-error: true\n')):
                with self.subTest(job=job, after=after):
                    changed = in_job(post, job, before, after)
                    self.assertNotEqual(changed, post)
                    self.assertIn(f'{job} must not continue on error', self.post_findings(changed))

    def test_smoke_jobs_keep_exactly_their_steps_in_order(self):
        # An added step is added wall time (every CI round fits 15 minutes), and the
        # machine guard of smoke and smoke-arm must run before the checkout.
        post = self.post()
        self.assertEqual(self.post_findings(post), [])
        for job, count, verify in (('smoke', 'six', 'Verify ${{ matrix.build_type }} smoke'),
                                   ('smoke-arm', 'six', 'Verify ${{ matrix.build_type }} smoke'),
                                   ('sanitizers', 'five', 'Verify the sanitizer smoke')):
            finding = f'{job} must keep exactly its {count} smoke steps, in order'
            name = f'      - name: {verify}\n'
            extra = '      - name: Warm the build tree\n        run: cmake --version\n'
            mutations = [
                ('first step added', '    steps:\n', '    steps:\n' + extra),
                ('step added before the verification', name, extra + name),
                ('pinned step renamed', '      - name: Set up Python\n',
                 '      - name: Set up Python 3.12\n'),
            ]
            steps = ci_preflight._steps(_jobs(post)[job])
            if job != 'sanitizers':
                guard, checkout = steps[1], steps[2]
                self.assertIn('Require the', guard)
                self.assertIn('Checkout the exact workflow head', checkout)
                mutations.append(('machine guard after the checkout',
                                  guard + '\n' + checkout, checkout + '\n' + guard))
            self.assertEqual(len(steps), {'six': 6, 'five': 5}[count])
            for label, before, after in mutations:
                with self.subTest(job=job, mutation=label):
                    changed = in_job(post, job, before, after)
                    self.assertNotEqual(changed, post)
                    self.assertIn(finding, self.post_findings(changed))

    def test_smoke_jobs_install_only_their_smoke_dependencies(self):
        post = self.post()
        self.assertEqual(self.post_findings(post), [])
        install = ('          sudo DEBIAN_FRONTEND=noninteractive apt-get install -y '
                   'libeigen3-dev tzdata-legacy ccache\n')
        for job in ('smoke', 'smoke-arm', 'sanitizers'):
            for label, after in (
                    ('package added', install.replace('ccache\n', 'ccache strace\n')),
                    ('package dropped', install.replace('tzdata-legacy ', '')),
                    ('second install line', install + '          sudo apt-get install -y valgrind\n')):
                with self.subTest(job=job, mutation=label):
                    changed = in_job(post, job, install, after)
                    self.assertNotEqual(changed, post)
                    self.assertIn(f'{job} must install only its smoke dependencies',
                                  self.post_findings(changed))


class PostLinuxBuildPolicy(unittest.TestCase):
    """Linux-only post builds: the real ci-post.yml's arm64 smoke and build gate,
    and no macOS job or release step."""

    def post(self):
        return (ROOT / '.github/workflows/ci-post.yml').read_text()

    def test_post_refuses_a_retired_macos_job(self):
        post = self.post()
        if 'build-macos' not in _jobs(post):
            post += ('\n  build-macos:\n    runs-on: macos-26\n'
                     '    steps:\n      - run: cmake --version\n')
        self.assertIn('ci-post.yml must keep only its pinned full-event jobs',
                      ci_preflight.pipeline_workflow_findings(post, 'ci-post.yml', pr=False))

    def test_post_gate_requires_the_arm_job(self):
        original = self.post()
        self.assertIn('smoke-arm', ci_preflight._needs(_jobs(original)['build-gate']))
        post = original.replace(', smoke-arm,', ',', 1)
        self.assertNotIn('smoke-arm', ci_preflight._needs(_jobs(post)['build-gate']))
        self.assertIn('build-gate must aggregate authz, every proof job, preflight and changes',
                      ci_preflight.pipeline_workflow_findings(post, 'ci-post.yml', pr=False))

    def test_post_arm_refuses_a_non_arm_runner(self):
        post = self.post()
        for runner in (HOSTED_X86, 'ubuntu-latest', 'ubuntu-22.04-arm', GKE_ARM):
            with self.subTest(runner=runner):
                changed = in_job(post, 'smoke-arm', runner_declaration(HOSTED_ARM),
                                 f'    runs-on: {runner}\n')
                self.assertNotEqual(changed, post)
                self.assertIn(f'ci-post.yml job smoke-arm must run on {HOSTED_ARM}',
                              ci_preflight.runner_findings({'ci-post.yml': changed}))

    def test_post_arm_requires_both_build_types(self):
        post = self.post()
        for build_type in ('Release', 'Debug'):
            with self.subTest(remaining=build_type):
                changed = in_job(post, 'smoke-arm', '        build_type: [Release, Debug]\n',
                                 f'        build_type: [{build_type}]\n')
                self.assertNotEqual(changed, post)
                self.assertIn('ci-post.yml smoke-arm must select exactly Release and Debug '
                              f'on {HOSTED_ARM}',
                              ci_preflight.runner_findings({'ci-post.yml': changed}))

    def test_release_prebuilt_refuses_retired_macos_steps(self):
        # Retain the matrix rollback refusal target after splitting the source.
        release = hosted_matrix_release_workflow(
            (ROOT / '.github/workflows/release.yml').read_text())
        for step in ("      - name: Install Eigen3 (macOS)\n"
                     "        if: runner.os == 'macOS'\n"
                     "        run: brew install eigen\n",
                     "      - name: Configure universal archive\n"
                     "        run: cmake -B build -DCMAKE_OSX_ARCHITECTURES=arm64\n"):
            with self.subTest(step=step):
                changed = in_job(release, 'prebuilt', '    steps:\n', '    steps:\n' + step)
                self.assertNotEqual(changed, release)
                self.assertIn('release.yml prebuilt must not contain macOS build steps',
                              ci_preflight.runner_findings({'release.yml': changed}))


class ActionPins(unittest.TestCase):
    SHA = '0123456789abcdef0123456789abcdef01234567'
    WORKFLOW = '.github/workflows/pinlint.yml'
    ACTION = '.github/actions/setup-live-curl/action.yml'

    @staticmethod
    def workflow(value, *, named=False):
        steps = ('      - name: External action\n'
                 f'        uses: {value}\n' if named else f'      - uses: {value}\n')
        return ('on: workflow_dispatch\njobs:\n  inspect:\n'
                f'    runs-on: {HOSTED_X86}\n'
                '    steps:\n' + steps)

    @staticmethod
    def finding(path, line, reference):
        return (f'{path}:{line}: third-party uses {reference!r} must be pinned to a '
                '40-character lowercase hex SHA with a trailing # v<version> comment')

    def pin_findings(self, text, *, composite=False, checker=None):
        # Use the existing contract entrypoint, so main fails for a missing
        # finding, not an import error for a newly introduced helper.
        sources = [(ROOT / path).read_text() for path in CI_SOURCES]
        checker = ci_workflow_findings if checker is None else checker
        if composite:
            findings = checker(*sources, curl_action=text)
            path = self.ACTION
        else:
            findings = checker(*sources, others={Path(self.WORKFLOW).name: text})
            path = self.WORKFLOW
        return [finding for finding in findings if finding.startswith(path + ':')]

    def assert_refused(self, value, reference, *, named=False, checker=None):
        self.assertEqual(
            self.pin_findings(self.workflow(value, named=named), checker=checker),
            [self.finding(self.WORKFLOW, 7 if named else 6, reference)])

    def test_mutable_tag_is_refused(self):
        self.assert_refused('actions/checkout@v4 # v4.2.2', 'actions/checkout@v4')

    def test_branch_ref_is_refused(self):
        self.assert_refused('actions/checkout@main # v4.2.2', 'actions/checkout@main',
                            named=True)

    def test_short_sha_is_refused(self):
        self.assert_refused('actions/checkout@0123456 # v4.2.2', 'actions/checkout@0123456')

    def test_sha_without_same_line_version_is_refused(self):
        reference = 'actions/checkout@' + self.SHA
        for value in (reference, reference + '\n        # v4.2.2'):
            with self.subTest(value=value):
                self.assert_refused(value, reference)

    def test_malformed_version_comments_are_refused(self):
        reference = 'actions/checkout@' + self.SHA
        for comment in ('# 4.2.2', '# vfour', '# v4..2', '# v4.2.',
                        '# v4.2.2 extra', '# v4.2.2-', '# v4.2.2+'):
            with self.subTest(comment=comment):
                self.assert_refused(reference + ' ' + comment, reference)

    def test_uppercase_sha_is_refused(self):
        reference = 'actions/checkout@' + self.SHA.upper()
        self.assert_refused(reference + ' # v4.2.2', reference)

    def test_quoted_mutable_values_are_refused(self):
        for quote in ('"', "'"):
            for named in (False, True):
                with self.subTest(quote=quote, named=named):
                    self.assert_refused(f'{quote}actions/checkout@v4{quote} # v4.2.2',
                                        'actions/checkout@v4', named=named)

    def test_reference_without_ref_is_refused(self):
        self.assert_refused('actions/checkout # v4.2.2', 'actions/checkout')

    def test_remote_reusable_workflow_is_refused(self):
        reference = 'example/shared/.github/workflows/build.yml@main'
        text = ('on: workflow_dispatch\njobs:\n  call:\n'
                f'    uses: {reference} # v1.2.3\n')
        self.assertEqual(self.pin_findings(text),
                         [self.finding(self.WORKFLOW, 4, reference)])

    def test_composite_step_is_refused(self):
        reference = 'actions/cache/restore@v4'
        text = ('name: Example\nruns:\n  using: composite\n  steps:\n'
                f'    - uses: {reference} # v4.2.2\n')
        self.assertEqual(self.pin_findings(text, composite=True),
                         [self.finding(self.ACTION, 5, reference)])

    @staticmethod
    def unsupported_finding(path, line, text, construct='flow mappings'):
        return (f'{path}:{line}: unsupported YAML construct in a workflow ({construct}): '
                f'rewrite it in plain block style; {text!r}')

    def assert_unsupported_step(self, step, *, composite=False, checker=None,
                                construct='flow mappings'):
        if composite:
            original = (ROOT / self.ACTION).read_text()
            self.assertTrue(original.endswith('\n'))
            number = len(original.splitlines()) + 1
            text = original + '    ' + step + '\n'
            path = self.ACTION
        else:
            original = self.workflow('actions/checkout@main')
            text = original.replace('- uses: actions/checkout@main', step, 1)
            self.assertNotEqual(text, original)
            number, path = 6, self.WORKFLOW
        self.assertEqual(self.pin_findings(text, composite=composite, checker=checker),
                         [self.unsupported_finding(path, number, step, construct)])

    def assert_yaml_refusals(self, text, rows):
        # The public checker already exists on f4a03dd712: a red result
        # is a behavioral mismatch, never a missing-helper/import failure.
        for path in (self.WORKFLOW, self.ACTION):
            with self.subTest(path=path):
                expected = [self.unsupported_finding(path, number, line, construct)
                            for number, construct, line in rows]
                self.assertEqual(ci_preflight.action_pin_findings({path: text}), expected)

    def test_escaped_quoted_keys_are_refused(self):
        for line in (r'- "\u0075ses": actions/checkout@main',
                     r'- "\x75ses": actions/checkout@main',
                     r'- "\U00000075ses": actions/checkout@main'):
            with self.subTest(line=line):
                self.assert_yaml_refusals(line + '\n', [(1, 'quoted keys', line)])

    def test_all_quoted_keys_are_refused(self):
        for key in ('"uses"', "'uses'", '"steps"', "'permissions'"):
            line = f'- {key}: actions/checkout@{self.SHA} # v4.4.0'
            with self.subTest(key=key):
                self.assert_yaml_refusals(line + '\n', [(1, 'quoted keys', line)])

    def test_explicit_keys_are_refused(self):
        text = '- ? uses\n  : actions/checkout@main\n'
        self.assert_yaml_refusals(text, [
            (1, 'explicit keys', '- ? uses'),
            (2, 'explicit keys', ': actions/checkout@main')])

    def test_anchors_are_refused_without_a_uses_key(self):
        line = 'steps: &checkout'
        self.assert_yaml_refusals(line + '\n', [(1, 'anchors', line)])

    def test_aliases_are_refused_without_a_uses_key(self):
        line = '- *checkout'
        self.assert_yaml_refusals(line + '\n', [(1, 'aliases', line)])

    def test_merge_keys_are_refused(self):
        line = '<<: *checkout'
        self.assert_yaml_refusals(line + '\n', [(1, 'merge keys', line)])

    def test_tags_are_refused(self):
        for tag in ('!!map', '!custom', '!<tag:yaml.org,2002:map>'):
            line = 'steps: ' + tag
            with self.subTest(tag=tag):
                self.assert_yaml_refusals(line + '\n', [(1, 'tags', line)])

    def test_anchored_multiline_mapping_is_refused(self):
        text = ('steps:\n'
                '  - &checkout {\n'
                f'      uses: actions/checkout@{self.SHA} # v4.4.0\n'
                '    }\n'
                '  - *checkout\n')
        self.assert_yaml_refusals(text, [
            (2, 'anchors', '- &checkout {'),
            (5, 'aliases', '- *checkout')])

    def test_anchored_run_scalar_is_refused_without_scanning_its_body(self):
        text = ("steps:\n  - run: &script |\n"
                "      printf '%s\\n' '\n"
                "      uses: actions/checkout@main\n"
                "      '\n")
        self.assert_yaml_refusals(text, [(2, 'anchors', '- run: &script |')])

    def test_flow_mappings_without_uses_are_refused(self):
        for line in ('env: {CHECKOUT: main}', '- {name: Checkout}', '- {}',
                     'env: {} trailing', '- { }', 'labels: [{}]',
                     'labels: [name: Checkout]'):
            with self.subTest(line=line):
                self.assert_yaml_refusals(line + '\n', [(1, 'flow mappings', line)])
        self.assert_yaml_refusals('env: {\n  CHECKOUT: main\n}\n',
                                 [(1, 'flow mappings', 'env: {')])

    def test_reported_flow_continuation_resumes_before_mutable_action(self):
        path = '.github/workflows/ci.yml'
        text = ('env: {\n'
                '  A: b", } # "\n'
                'steps:\n'
                '  - uses: actions/checkout@main\n')
        self.assertEqual(ci_preflight.action_pin_findings({path: text}), [
            self.unsupported_finding(path, 1, 'env: {'),
            self.finding(path, 4, 'actions/checkout@main')])

    def test_refused_flow_continuations_count_delimiters_despite_plain_quotes(self):
        cases = (
            ('env: {', 'A: b", } # "'),
            ('env: {', "A: b', } # '"),
            ('env: {', 'A: [b", linux]} # "'),
            ('env: {', "A: [b', {B: value}]} # '"),
            ('options: [{', 'A: b", }] # "'),
            ('options: [[{', "A: b', }]] # '"),
        )
        for opening, continuation in cases:
            text = ('steps:\n  - ' + opening + '\n'
                    '      ' + continuation + '\n'
                    '    uses: actions/checkout@main\n')
            for path in (self.WORKFLOW, self.ACTION):
                with self.subTest(opening=opening, continuation=continuation, path=path):
                    # The uses key is deeper than the opening line: outdent
                    # recovery alone cannot make this assertion pass.
                    self.assertEqual(ci_preflight.action_pin_findings({path: text}), [
                        self.unsupported_finding(path, 2, '- ' + opening),
                        self.finding(path, 4, 'actions/checkout@main')])

    def test_refused_flow_continuations_end_at_outdent_even_with_unbalanced_depth(self):
        for prefix, indent in (('', ''), ('options:\n', '  ')):
            opening = indent + 'env: {'
            # The quoted { adds depth in the conservative scan; the embedded
            # quote after b masks the real closer on the old implementation.
            continuation = indent + '  A: "{", B: b", } # "'
            for following, uses_line in (
                    (indent + 'uses: actions/checkout@main\n', 3),
                    (indent + 'uses: actions/checkout@main # }\n', 3),
                    ('steps:\n  - uses: actions/checkout@main\n', 4)):
                text = prefix + opening + '\n' + continuation + '\n' + following
                offset = 1 if prefix else 0
                for path in (self.WORKFLOW, self.ACTION):
                    with self.subTest(prefix=prefix, following=following, path=path):
                        self.assertEqual(ci_preflight.action_pin_findings({path: text}), [
                            self.unsupported_finding(path, 1 + offset, opening.strip(' ')),
                            self.finding(path, uses_line + offset, 'actions/checkout@main')])

    def test_empty_sequences_require_a_whole_plain_key_value(self):
        for line in ('- []', 'labels: [[]]', 'labels: [] trailing'):
            with self.subTest(line=line):
                self.assert_yaml_refusals(line + '\n', [(1, 'empty collections', line)])

    def test_properties_inside_flow_sequences_are_refused(self):
        for value, construct in (('&runner linux', 'anchors'), ('*runner', 'aliases'),
                                 ('!!str linux', 'tags'), ('? uses', 'explicit keys')):
            line = 'runs-on: [' + value + ']'
            with self.subTest(value=value):
                self.assert_yaml_refusals(line + '\n', [(1, construct, line)])

    def test_flow_sequence_quotes_cannot_mask_mappings_or_comments(self):
        for quote in ('"', "'"):
            line = (f'options: [a{quote}, {{uses: actions/checkout@main}}] '
                    f'# {quote}]')
            with self.subTest(quote=quote):
                self.assert_yaml_refusals(line + '\n', [(1, 'flow mappings', line)])
                code, visible, _ = ci_preflight._action_yaml_visible(
                    line.split(': ', 1)[1])
                self.assertEqual(code, line.split(': ', 1)[1].split(' # ', 1)[0])
                self.assertIn('{uses: actions/checkout@main}', visible)

    def test_quotes_in_flow_sequences_must_start_an_element(self):
        for value in ('[a"b"]', "[a'b']", '["a" "b"]', "['a' 'b']",
                      '[linux, [a"b"]]'):
            line = 'options: ' + value
            with self.subTest(value=value):
                self.assert_yaml_refusals(line + '\n', [(1, 'quoted scalars', line)])
        for first in ('options: [', 'options: [linux,', 'options: [linux'):
            line = 'a"b"]'
            with self.subTest(first=first):
                self.assert_yaml_refusals(first + '\n  ' + line + '\n',
                                         [(2, 'quoted scalars', line)])

    def test_flow_quotes_at_element_start_preserve_data_and_scan_resumption(self):
        text = ('runs-on: ["self-hosted", "pf-gcp-pr"]\n'
                'branches: [main]\n'
                'needs: [a, b]\n'
                'options: ["a # {uses: actions/checkout@main}",\n'
                "  ['it''s # data', linux]] # actual comment\n")
        self.assertEqual(ci_preflight.action_pin_findings({self.WORKFLOW: text}), [])
        text += '- uses: actions/upload-artifact@main\n'
        self.assertEqual(ci_preflight.action_pin_findings({self.WORKFLOW: text}), [
            self.finding(self.WORKFLOW, 6, 'actions/upload-artifact@main')])

    def test_unicode_whitespace_at_line_start_is_refused(self):
        spaces = ('\u0085', '\u00a0', '\u1680', '\u2000', '\u2001', '\u2002',
                  '\u2003', '\u2004', '\u2005', '\u2006', '\u2007', '\u2008',
                  '\u2009', '\u200a', '\u2028', '\u2029', '\u202f', '\u205f',
                  '\u3000', '\ufeff')
        for space in spaces:
            line = space + '#hidden: {uses: actions/checkout@main}'
            construct = (f'unsupported line break U+{ord(space):04X}'
                         if space in '\u0085\u2028\u2029' else 'unsupported whitespace')
            for prefix in ('', 'name: Example\n'):
                with self.subTest(space=repr(space), prefix=prefix):
                    self.assert_yaml_refusals(
                        prefix + line + '\n',
                        [(1 if not prefix else 2, construct, line)])

    def test_unicode_whitespace_around_separators_is_refused(self):
        for space in ('\u0085', '\u00a0', '\u2028', '\u2029', '\ufeff'):
            construct = (f'unsupported line break U+{ord(space):04X}'
                         if space in '\u0085\u2028\u2029' else 'unsupported whitespace')
            for line in (f'name{space}: Example', f'name:{space}Example',
                         f'name: Example{space}#hidden: {{uses: actions/checkout@main}}',
                         f'name: Example #{space}hidden: {{uses: actions/checkout@main}}',
                         f'name: Example{space}: hidden', f'name: Example:{space}hidden'):
                with self.subTest(space=repr(space), line=line):
                    self.assert_yaml_refusals(line + '\n', [(1, construct, line)])

    def test_unsupported_line_breaks_in_block_scalars_refuse_the_whole_file(self):
        for separator in ('\r', '\u0085', '\u2028', '\u2029', '\v', '\f'):
            for prefix, body, following, number in (
                    ('steps:\n  - run: |\n', '      echo ok',
                     '  - uses: actions/checkout@main', 3),
                    ('steps:\n  - run: |\n', '     ',
                     '  - uses: actions/checkout@main', 3),
                    ('name: Example\nruns:\n  using: composite\n  steps:\n'
                     '    - shell: bash\n      run: |\n', '        echo ok',
                     '    - uses: actions/checkout@main', 7)):
                line = body + separator + following
                with self.subTest(separator=repr(separator), prefix=prefix, body=body):
                    self.assert_yaml_refusals(prefix + line + '\n', [
                        (number, f'unsupported line break U+{ord(separator):04X}',
                         line.strip(' \t'))])

    def test_unsupported_line_breaks_in_comments_refuse_the_whole_file(self):
        for separator in ('\r', '\u0085', '\u2028', '\u2029', '\v', '\f'):
            line = '  # comment' + separator + '  - uses: actions/checkout@main'
            with self.subTest(separator=repr(separator)):
                self.assert_yaml_refusals('steps:\n' + line + '\n', [
                    (2, f'unsupported line break U+{ord(separator):04X}',
                     line.strip(' \t'))])

    def test_c0_controls_in_block_scalars_and_comments_refuse_the_whole_file(self):
        for codepoint in range(0x20):
            if codepoint in (0x09, 0x0a, 0x0b, 0x0c, 0x0d):
                continue  # TAB/LF/CRLF controls and the six line breaks have separate rows.
            control = chr(codepoint)
            for prefix, line, number in (
                    ('run: |\n', '  echo ' + control + 'ok', 2),
                    ('name: Example\n', '# comment ' + control + 'text', 2)):
                with self.subTest(codepoint=codepoint, prefix=prefix):
                    self.assert_yaml_refusals(prefix + line + '\n', [
                        (number, f'unsupported control character U+{codepoint:04X}',
                         line.strip(' \t'))])

    def test_file_character_refusal_reports_only_the_first_offense_before_scanning(self):
        first = '  echo \x01ok'
        text = ('uses: actions/checkout@main\r\n'
                'run: |\r\n' + first + '\r\n'
                '# later \u2028\n')
        for path, other in ((self.WORKFLOW, self.ACTION), (self.ACTION, self.WORKFLOW)):
            with self.subTest(path=path):
                self.assertEqual(ci_preflight.action_pin_findings({
                    path: text, other: 'uses: actions/upload-artifact@main\n'}), [
                        self.unsupported_finding(
                            path, 3, first.strip(' '), 'unsupported control character U+0001'),
                        self.finding(other, 1, 'actions/upload-artifact@main')])

    def test_crlf_block_scalar_resumption_and_non_ascii_text_remain_supported(self):
        text = ('steps:\n'
                '  - run: |\n'
                '      echo café — →\tdata\n'
                '      uses: actions/checkout@main\n'
                '  # café — →\n'
                f'  - uses: actions/upload-artifact@{self.SHA} # v4.4.0\n')
        for newline in ('\n', '\r\n'):
            for path in (self.WORKFLOW, self.ACTION):
                with self.subTest(newline=newline, path=path):
                    sources = {path: text.replace('\n', newline)}
                    self.assertEqual(ci_preflight.action_pin_findings(sources), [])
                    changed = sources[path].replace(
                        f'actions/upload-artifact@{self.SHA}', 'actions/upload-artifact@main', 1)
                    self.assertNotEqual(changed, sources[path])
                    self.assertEqual(ci_preflight.action_pin_findings({path: changed}), [
                        self.finding(path, 6, 'actions/upload-artifact@main')])

    def test_unterminated_expressions_with_many_quotes_are_refused(self):
        # Thread-free, with no timing threshold: the large input cannot finish
        # in normal test flow with the old exponentially backtracking regex.
        for count in (100, 5000, 200000):
            line = 'name: ${{' + "'" * count
            with self.subTest(count=count):
                self.assert_yaml_refusals(line + '\n', [(1, 'expressions', line)])

    def test_expression_strings_keep_delimiters_and_doubled_quotes_opaque(self):
        text = ("name: ${{ format('it''s # }} uses: {0}', 'ignored') }}\n"
                "options: [${{ format('}} # uses: {0}', 'ignored') }}, linux]\n")
        self.assertEqual(ci_preflight.action_pin_findings({self.WORKFLOW: text}), [])
        text += '- uses: actions/checkout@main\n'
        self.assertEqual(ci_preflight.action_pin_findings({self.WORKFLOW: text}), [
            self.finding(self.WORKFLOW, 3, 'actions/checkout@main')])

    def test_backslashes_in_yaml_quoted_values_are_refused(self):
        for line in (r'name: "line\nbreak"', r"name: 'line\nbreak'",
                     r'runs-on: ["self\u002dhosted", linux]'):
            with self.subTest(line=line):
                self.assert_yaml_refusals(line + '\n', [(1, 'quoted escapes', line)])

    def test_quoted_values_must_end_on_their_line(self):
        for line in ('name: "unfinished', "name: 'finished' trailing", 'labels: ["unfinished'):
            with self.subTest(line=line):
                self.assert_yaml_refusals(line + '\n', [(1, 'quoted scalars', line)])

    def test_flow_sequence_boundaries_are_refused(self):
        for line in ('labels: [linux][windows]', 'labels: [linux] [windows]',
                     'labels: [linux] trailing', 'labels: [[linux] windows]',
                     'labels: [linux,'):
            with self.subTest(line=line):
                self.assert_yaml_refusals(line + '\n', [(1, 'flow sequences', line)])

    def test_tab_indentation_is_refused(self):
        for prefix in ('\t', ' \t', '\t  '):
            line = prefix + f'- uses: actions/checkout@{self.SHA} # v4.4.0'
            with self.subTest(prefix=prefix):
                self.assert_yaml_refusals(line + '\n',
                                         [(1, 'tab indentation', line.strip())])
        line = f'-\tuses: actions/checkout@{self.SHA} # v4.4.0'
        self.assert_yaml_refusals(line + '\n', [(1, 'tab indentation', line)])
        self.assert_yaml_refusals('\t\n', [(1, 'tab indentation', '')])

    def test_workflow_document_markers_are_refused(self):
        for marker in ('---', '...', '--- # another document', '... # end'):
            text = 'name: Example\n' + marker + '\n'
            with self.subTest(marker=marker):
                self.assert_yaml_refusals(text, [(2, 'document markers', marker)])

    def test_uses_requires_a_same_line_scalar(self):
        for value in ('', '|', '>-', '{}', '[]', '[./local]'):
            line = '- uses:' + (' ' + value if value else '')
            with self.subTest(value=value):
                self.assert_yaml_refusals(line + '\n', [(1, 'uses keys', line)])

    def test_unrecognised_block_lines_are_refused(self):
        line = '%YAML 1.2'
        self.assert_yaml_refusals(line + '\n', [(1, 'block structure', line)])

    def test_supported_yaml_values_and_collections_remain_accepted(self):
        for value in ('{}', '{ }', '{ \t}', '[]', '[ ]', '[\t ]',
                      '[linux, [windows, macos]]'):
            with self.subTest(value=value):
                self.assertEqual(ci_preflight.action_pin_findings(
                    {self.WORKFLOW: 'options: ' + value + ' # supported value\n'}), [])
        text = ('permissions: {} # no permissions\n'
                'options: [] # no options\n'
                'branches: [main]\n'
                'runs-on: ["self-hosted", "pf-gcp-pr"]\n'
                "cron: '30 1 * * *'\n"
                "paths-ignore: ['.github/**']\n"
                'shell: python3 {0}\n'
                "run: printf '%s\\n' \"${NEXT}\" > VERSION\n"
                'group: prefix-${{ github.workflow }}-${{ github.run_id }}\n'
                "if: ${{ !cancelled() && contains('uses: & ! {', 'x') }}\n"
                'labels: [linux,\n'
                '  "self-hosted"]\n'
                'steps:\n'
                f'  - uses: "actions/checkout@{self.SHA}" # v4.4.0\n')
        for newline in ('\n', '\r\n'):
            with self.subTest(newline=newline):
                sources = {self.WORKFLOW: text.replace('\n', newline)}
                self.assertEqual(ci_preflight.action_pin_findings(sources), [])
                changed = sources[self.WORKFLOW].replace(
                    f'actions/checkout@{self.SHA}', 'actions/checkout@main', 1)
                self.assertEqual(ci_preflight.action_pin_findings({self.WORKFLOW: changed}), [
                    self.finding(self.WORKFLOW, 14, 'actions/checkout@main')])

    def test_script_and_other_block_scalar_bodies_are_excluded(self):
        for key in ('run', 'script', 'path', 'restore-keys'):
            for indicator in ('|+', '|-', '>2-', '|2+', '>+2'):
                with self.subTest(key=key, indicator=indicator):
                    text = (f'with:\n  {key}: {indicator}\n'
                            '    - "\\u0075ses": actions/checkout@main\n'
                            '    ? uses\n'
                            '    <<: *checkout\n'
                            '    steps: &checkout {uses: actions/checkout@main}\n'
                            '    ---\n'
                            '    \t!!str uses: actions/checkout@main\n'
                            '  next: value\n')
                    self.assertEqual(ci_preflight.action_pin_findings({self.WORKFLOW: text}), [])
                    text += '- uses: actions/upload-artifact@main\n'
                    self.assertEqual(ci_preflight.action_pin_findings({self.WORKFLOW: text}), [
                        self.finding(self.WORKFLOW, 10, 'actions/upload-artifact@main')])

    def test_sequence_item_block_scalar_bodies_are_excluded(self):
        for indicator in ('|', '>-', '|2+', '|+2', '>2-'):
            text = (f'args:\n  - {indicator}\n'
                    '    uses: actions/checkout@main\n')
            with self.subTest(indicator=indicator):
                self.assertEqual(ci_preflight.action_pin_findings({self.WORKFLOW: text}), [])
                text += '  - uses: actions/upload-artifact@main\n'
                self.assertEqual(ci_preflight.action_pin_findings({self.WORKFLOW: text}), [
                    self.finding(self.WORKFLOW, 4, 'actions/upload-artifact@main')])

    def test_sequence_mapping_block_scalar_resumes_at_key_indent(self):
        for key in ('run', 'script'):
            for indicator in ('|', '>-', '|2+'):
                text = (f'args:\n  - {key}: {indicator}\n'
                        '      uses: actions/checkout@main\n'
                        '    uses: actions/upload-artifact@main\n')
                with self.subTest(key=key, indicator=indicator):
                    self.assertEqual(ci_preflight.action_pin_findings({self.WORKFLOW: text}), [
                        self.finding(self.WORKFLOW, 4, 'actions/upload-artifact@main')])

    def test_flow_mapping_mutable_steps_are_refused(self):
        steps = (
            '- {uses: actions/checkout@main}',
            '- { uses : actions/checkout@main }',
            '- {"uses": "actions/checkout@main"}',
            "- { 'uses' : 'actions/checkout@main' }",
            '- {"uses":"actions/checkout@main"}',
            '- {name: External action, uses: actions/checkout@main}',
            '- {name: External action, "uses" : actions/checkout@main, with: {fetch-depth: 0}}',
            "- {with: {fetch-depth: 0}, 'uses': actions/checkout@main}",
            '- name: External action, uses: actions/checkout@main',
            "- name: External action, 'uses' : actions/checkout@main",
            '- uses: ./.github/actions/local, uses: actions/checkout@main',
            '- uses: docker://alpine:3.20, "uses": actions/checkout@main',
            '- {&key "uses": actions/checkout@main}',
            '- {!!str uses: actions/checkout@main}',
        )
        for composite in (False, True):
            for step in steps:
                with self.subTest(composite=composite, step=step):
                    construct = ('flow mappings' if step.startswith('- {')
                                 else 'inline mapping keys')
                    self.assert_unsupported_step(step, composite=composite, construct=construct)

    def test_pinned_flow_mapping_is_refused_as_unsupported(self):
        step = f'- {{uses: actions/checkout@{self.SHA}}} # v4.4.0'
        for composite in (False, True):
            with self.subTest(composite=composite):
                self.assert_unsupported_step(step, composite=composite)

    def test_multiline_flow_mapping_is_refused_as_unsupported(self):
        line = f'uses: actions/checkout@{self.SHA} # v4.4.0'
        original = self.workflow('actions/checkout@main')
        text = original.replace('- uses: actions/checkout@main',
                                '- {\n          ' + line + '\n        }', 1)
        self.assertNotEqual(text, original)
        self.assertEqual(self.pin_findings(text),
                         [self.unsupported_finding(self.WORKFLOW, 6, '- {')])

    def test_flow_mapping_reusable_workflow_is_refused(self):
        line = 'call: {uses: example/shared/.github/workflows/build.yml@main}'
        text = 'on: workflow_dispatch\njobs:\n  ' + line + '\n'
        self.assertEqual(self.pin_findings(text),
                         [self.unsupported_finding(self.WORKFLOW, 3, line)])

    def test_run_script_uses_text_is_not_a_yaml_key(self):
        for indicator in ('|', '|-', '|+', '|2', '>', '>-', '>+', '>2-'):
            with self.subTest(indicator=indicator):
                script = (f'      - run: {indicator}\n'
                          "          printf '%s\\n' '\n"
                          '          uses: actions/checkout@main\n'
                          "          '\n"
                          '          # {uses: actions/checkout@main}\n'
                          '          echo "uses: actions/checkout@main"\n')
                text = self.workflow('actions/checkout@main').replace(
                    '      - uses: actions/checkout@main\n', script, 1)
                self.assertEqual(self.pin_findings(text), [])
                number = len(text.splitlines()) + 1
                text += '      - uses: actions/upload-artifact@main\n'
                self.assertEqual(self.pin_findings(text), [
                    self.finding(self.WORKFLOW, number, 'actions/upload-artifact@main')])
        # Quoted YAML values and comments must not expose apparent flow keys.
        text = ('on: workflow_dispatch\njobs:\n  inspect:\n'
                f'    runs-on: {HOSTED_X86}\n    steps:\n'
                '      - name: "Example, uses: actions/checkout@main"\n'
                '        run: \'echo "{uses: actions/checkout@main}"\'\n'
                '      - name: A plain scalar mentioning uses:literal\n'
                '        run: "true"\n'
                '      # - {"uses": actions/checkout@main}\n')
        self.assertEqual(self.pin_findings(text), [])

    def test_removing_unsupported_shape_branch_is_detected(self):
        step = '- {uses: actions/checkout@main}'
        sources = {self.WORKFLOW: self.workflow('actions/checkout@main').replace(
            '- uses: actions/checkout@main', step, 1)}
        expected = [self.unsupported_finding(self.WORKFLOW, 6, step)]
        self.assertEqual(ci_preflight.action_pin_findings(sources), expected)
        source = inspect.getsource(ci_preflight.action_uses)
        start = source.index('            if unsupported is not None:\n')
        end = source.index("            if not key or key.group(1) != 'uses':\n", start)
        guard = source[start:end]
        self.assertEqual(source.count(guard), 1)
        mutant = source.replace(guard, '', 1)
        namespace = dict(ci_preflight.action_pin_findings.__globals__)
        exec(compile(mutant, '<unsupported-action-shape-check-removed>', 'exec'), namespace)
        exec(compile(inspect.getsource(ci_preflight.action_pin_findings),
                     '<action-pin-check-with-mutant-extractor>', 'exec'), namespace)
        # Exercise real extraction and validation with the refusal branch removed.
        with self.assertRaises(AssertionError):
            self.assertEqual(namespace['action_pin_findings'](sources), expected)

    def test_every_offending_line_is_reported(self):
        text = self.workflow('actions/checkout@main # v4.2.2')
        text += '      - uses: actions/upload-artifact@v4 # v4.6.2\n'
        self.assertEqual(self.pin_findings(text), [
            self.finding(self.WORKFLOW, 6, 'actions/checkout@main'),
            self.finding(self.WORKFLOW, 7, 'actions/upload-artifact@v4'),
        ])

    def test_pinned_quoted_and_local_shapes_are_accepted(self):
        for named in (False, True):
            for quote in ('', '"', "'"):
                for version in ('v4', 'v4.2.2', 'v1.12.0', 'v4.2.2-rc.1',
                                'v4.2.2+build.7', 'v4.2.2-rc.1+build.7'):
                    value = f'{quote}actions/checkout@{self.SHA}{quote} # {version}'
                    with self.subTest(value=value, named=named):
                        self.assertEqual(self.pin_findings(self.workflow(value, named=named)), [])
                for reference in ('./.github/actions/x', './.github/workflows/y.yml',
                                  'docker://alpine:3.20'):
                    with self.subTest(reference=reference, quote=quote, named=named):
                        value = quote + reference + quote
                        text = self.workflow(value, named=named)
                        text += '      # - uses: actions/checkout@main\n'
                        self.assertEqual(self.pin_findings(text), [])

    @staticmethod
    def run_contract(tree):
        output = io.StringIO()
        with mock.patch.object(ci_preflight, 'ROOT', tree), \
                mock.patch.object(sys, 'argv', ['ci_preflight.py', '--check-ci-workflow']), \
                contextlib.redirect_stdout(output):
            code = ci_preflight.main()
        return code, output.getvalue()

    def test_nested_action_yml_and_yaml_are_discovered(self):
        with tempfile.TemporaryDirectory() as directory:
            tree = Path(directory)
            # Copy data inputs only; the real, already imported checker runs.
            shutil.copytree(ROOT / '.github/workflows', tree / '.github/workflows')
            shutil.copytree(ROOT / '.github/actions', tree / '.github/actions')
            copy_registration_files(tree)
            paths = ('.github/actions/nested/alpha/action.yml',
                     '.github/actions/nested/beta/action.yaml')
            reference = 'actions/cache/save@main'
            for name in paths:
                path = tree / name
                path.parent.mkdir(parents=True)
                path.write_text('name: Example\nruns:\n  using: composite\n  steps:\n'
                                f'    - uses: {reference} # v4.2.2\n')
            code, output = self.run_contract(tree)
            self.assertEqual(
                [line for line in output.splitlines()
                 if any(line.startswith(name + ':') for name in paths)],
                [self.finding(name, 5, reference) for name in paths])
            self.assertEqual(code, 1, output)

    def test_removing_pin_check_is_detected(self):
        value, reference = 'actions/checkout@main # v4.2.2', 'actions/checkout@main'
        self.assert_refused(value, reference)
        source = inspect.getsource(ci_workflow_findings)
        guard = '    findings += action_pin_findings(action_sources)\n'
        self.assertEqual(source.count(guard), 1)
        mutant = source.replace(guard, '', 1)
        namespace = dict(ci_workflow_findings.__globals__)
        exec(compile(mutant, '<action-pin-check-removed>', 'exec'), namespace)
        # Delete the actual integration call, then apply the same regression
        # assertion to that function. No checker result is stubbed.
        with self.assertRaises(AssertionError):
            self.assert_refused(value, reference, checker=namespace['ci_workflow_findings'])

    # Expected to fail with the new check on base c82fd00e until the separate
    # action-pins lane lands. Keep this a normal test, never an xfail or skip.
    def test_real_tree_has_only_versioned_action_pins(self):
        self.assert_refused('actions/checkout@main # v4.2.2', 'actions/checkout@main')
        for tier in ('all', 'fast', 'github-only'):
            plan = {entry[0]: entry for entry in check_commands(ROOT, tier=tier)}
            self.assertEqual(plan['ci-workflow-contract'], (
                'ci-workflow-contract',
                [sys.executable, str(ROOT / 'scripts/ci_preflight.py'), '--check-ci-workflow']))
        code, output = self.run_contract(ROOT)
        self.assertEqual(code, 0, output)


def copy_registration_files(tree):
    (tree / 'tests').mkdir()
    (tree / 'runner').mkdir()
    for path in ('tests/CMakeLists.txt', 'runner/CMakeLists.txt'):
        shutil.copyfile(ROOT / path, tree / path)
    shutil.copytree(ROOT / 'tests/lanes.d', tree / 'tests/lanes.d')


class CiFileLoading(unittest.TestCase):
    """The stages read tracked CI files as stored: bytes, strict UTF-8, no newline translation.

    Every test writes real files into a temporary tree laid out like the
    repository and runs main(), the entry point CI runs, over it. A checker
    handed a string never passes through the loaders, and the loaders are where
    a bare CR used to vanish: Path.read_text() decodes in universal-newline mode.
    """
    DOCS = '.github/workflows/docs.yml'
    DOCS_POST = '.github/workflows/docs-post.yml'
    CONFIG = '.github/actionlint.yaml'
    CMAKE = 'tests/CMakeLists.txt'
    HELPER = 'scripts/build_prebuilt_bookworm.sh'
    CONSUMER = 'scripts/check_shipped_archive_runtime.sh'
    IMAGE_PIN = '.github/engine-toolchain-image.txt'

    @staticmethod
    def action_sources():
        """Every file the action-pin lint reads, relative to the repository root."""
        paths = sorted(path for path in (ROOT / '.github/workflows').iterdir()
                       if path.suffix in ('.yml', '.yaml'))
        for name in ('action.yml', 'action.yaml'):
            paths.extend(sorted((ROOT / '.github/actions').rglob(name)))
        return [path.relative_to(ROOT).as_posix() for path in paths]

    def workflow_sources(self):
        return [name for name in self.action_sources() if name.startswith('.github/workflows/')]

    def make_tree(self, *, include_helper=True):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        tree = Path(directory.name)
        shutil.copytree(ROOT / '.github/workflows', tree / '.github/workflows')
        shutil.copytree(ROOT / '.github/actions', tree / '.github/actions')
        shutil.copyfile(ROOT / self.CONFIG, tree / self.CONFIG)
        shutil.copyfile(ROOT / CiFileLoading.IMAGE_PIN, tree / CiFileLoading.IMAGE_PIN)
        copy_registration_files(tree)
        (tree / 'scripts').mkdir(exist_ok=True)
        shutil.copyfile(ROOT / CiFileLoading.CONSUMER, tree / CiFileLoading.CONSUMER)
        if include_helper:
            helper = CiFileLoading.HELPER
            shutil.copyfile(ROOT / helper, tree / helper)
        return tree

    def crlf_tree(self, names):
        tree = self.make_tree()
        for name in names:
            original = (ROOT / name).read_bytes()
            self.assertNotIn(b'\r', original, name)
            (tree / name).write_bytes(original.replace(b'\n', b'\r\n'))
        return tree

    def test_workflow_stage_requires_new_slow_rows_to_be_pinned(self):
        tree = self.make_tree()
        path = 'tests/lanes.d/extra.cmake'
        (tree / path).write_text(
            'if(UNIX)\n'
            '  add_test(NAME test_extra COMMAND extra)\n'
            '  set_tests_properties(test_extra PROPERTIES LABELS slow)\n'
            'endif()\n')
        code, output = self.run_stage(tree, '--check-ci-workflow')
        self.assertEqual(code, 1, output)
        self.assertEqual(output.splitlines(), [
            f'slow row not pinned: test_extra ({path}:3): add it to PINNED_SLOW_TEST_ROWS'])

    @staticmethod
    def run_stage(tree, flag):
        output = io.StringIO()
        with mock.patch.object(ci_preflight, 'ROOT', tree), \
                mock.patch.object(sys, 'argv', ['ci_preflight.py', flag]), \
                contextlib.redirect_stdout(output):
            code = ci_preflight.main()
        return code, output.getvalue()

    @staticmethod
    def about(output, name):
        """The stage's lines about one file."""
        return [line for line in output.splitlines() if line.startswith(name + ':')]

    @staticmethod
    def not_utf8(name, line, offset):
        return (f'{name}:{line}: not valid UTF-8 (invalid start byte at byte offset {offset}): '
                'save the file as UTF-8')

    @staticmethod
    def bare_cr_finding(name, changed):
        """The finding for the first bare CR of `changed`: its LF-delimited line and text."""
        index = changed.index(b'\r')
        number = changed.count(b'\n', 0, index) + 1
        source = changed.decode('utf-8').split('\n')[number - 1].strip(' \t')
        return ActionPins.unsupported_finding(
            name, number, source, 'unsupported line break U+000D')

    def assert_bare_cr_refused(self, name, changed):
        """main() over a tree holding `changed` as `name` must name its first bare CR."""
        tree = self.make_tree()
        (tree / name).write_bytes(changed)
        code, output = self.run_stage(tree, '--check-ci-workflow')
        self.assertEqual(self.about(output, name), [self.bare_cr_finding(name, changed)], output)
        self.assertEqual(code, 1, output)

    def assert_undecodable_is_a_finding(self, name, flag):
        """An invalid byte appended to a real file is a finding that names it, never a crash."""
        original = (ROOT / name).read_bytes()
        self.assertTrue(original.endswith(b'\n'), name)
        tree = self.make_tree()
        (tree / name).write_bytes(original + b'# \xff\n')
        try:
            code, output = self.run_stage(tree, flag)
        except UnicodeError as error:
            self.fail(f'{flag} crashed on an undecodable {name}: {error}')
        self.assertEqual(self.about(output, name), [
            self.not_utf8(name, original.count(b'\n') + 1, len(original) + 2)], output)
        self.assertEqual(code, 1, output)

    def test_a_bare_cr_in_place_of_the_final_lf_of_any_real_source_is_refused(self):
        sources = self.action_sources()
        self.assertTrue(any(name.startswith('.github/workflows/') for name in sources))
        self.assertTrue(any(name.startswith('.github/actions/') for name in sources))
        for name in sources:
            with self.subTest(name=name):
                original = (ROOT / name).read_bytes()
                self.assertTrue(original.endswith(b'\n') and b'\r' not in original)
                self.assert_bare_cr_refused(name, original[:-1] + b'\r')

    def test_a_bare_cr_between_two_lines_of_a_real_workflow_is_refused(self):
        original = (ROOT / self.DOCS).read_bytes()
        self.assertEqual(original.count(b'\non:\n'), 1)
        self.assert_bare_cr_refused(self.DOCS, original.replace(b'\non:\n', b'\non:\r', 1))

    def test_the_stage_argv_ci_runs_refuses_the_reported_input(self):
        # No mock at all: the stage's own argv in a child process, over a copy
        # of the tree whose docs.yml has its final LF replaced by a CR.
        changed = (ROOT / self.DOCS).read_bytes()[:-1] + b'\r'
        tree = self.make_tree()
        shutil.copytree(ROOT / 'scripts', tree / 'scripts',
                        ignore=shutil.ignore_patterns('__pycache__', '*.pyc'),
                        dirs_exist_ok=True)
        (tree / self.DOCS).write_bytes(changed)
        argv = {entry[0]: entry[1] for entry in check_commands(tree)}['ci-workflow-contract']
        result = subprocess.run(argv, cwd=tree, capture_output=True, text=True)
        output = result.stdout + result.stderr
        self.assertEqual(self.about(output, self.DOCS), [self.bare_cr_finding(self.DOCS, changed)],
                         output)
        self.assertEqual(result.returncode, 1, output)

    def test_crlf_copies_of_every_stage_input_are_accepted_and_still_scanned(self):
        tree = self.crlf_tree([*self.action_sources(), self.CMAKE])
        code, output = self.run_stage(tree, '--check-ci-workflow')
        self.assertEqual(code, 0, output)
        self.assertIn('runners and time limits OK', output)
        # Zero findings must mean the grammar was checked: a mutable action
        # after the last block scalar of a CRLF file is found on its own line.
        original = (ROOT / self.DOCS).read_bytes()
        (tree / self.DOCS).write_bytes(original.replace(b'\n', b'\r\n')
                                       + b'      - uses: actions/checkout@main\r\n')
        code, output = self.run_stage(tree, '--check-ci-workflow')
        self.assertEqual(self.about(output, self.DOCS), [ActionPins.finding(
            self.DOCS, original.count(b'\n') + 1, 'actions/checkout@main')], output)
        self.assertEqual(code, 1, output)

    def test_required_bookworm_helper_is_copied_from_the_genuine_source(self):
        tree = self.make_tree()
        self.assertEqual((tree / self.HELPER).read_bytes(), (ROOT / self.HELPER).read_bytes())
        self.assertFalse((tree / self.HELPER).is_symlink())
        code, output = self.run_stage(tree, '--check-ci-workflow')
        self.assertEqual(code, 0, output)

    def test_required_bookworm_consumer_is_copied_from_the_genuine_source(self):
        consumer = CiFileLoading.CONSUMER
        tree = self.make_tree()
        self.assertEqual((tree / consumer).read_bytes(), (ROOT / consumer).read_bytes())
        self.assertFalse((tree / consumer).is_symlink())
        code, output = self.run_stage(tree, '--check-ci-workflow')
        self.assertEqual(code, 0, output)

    def test_missing_or_symlink_bookworm_helper_is_refused(self):
        finding = 'release prebuilt Bookworm helper must be a regular source file'
        for kind in ('missing', 'file-symlink', 'parent-symlink'):
            with self.subTest(kind=kind):
                tree = self.make_tree(include_helper=False)
                if kind != 'missing':
                    genuine = tree / 'helper-inputs'
                    genuine.mkdir()
                    shutil.copyfile(ROOT / self.HELPER, genuine / 'build_prebuilt_bookworm.sh')
                    if kind == 'parent-symlink':
                        shutil.rmtree(tree / 'scripts')
                        (tree / 'scripts').symlink_to(genuine, target_is_directory=True)
                    else:
                        (tree / 'scripts').mkdir(exist_ok=True)
                        (tree / self.HELPER).symlink_to(genuine / 'build_prebuilt_bookworm.sh')
                code, output = self.run_stage(tree, '--check-ci-workflow')
                self.assertEqual(code, 1, output)
                self.assertIn(finding, output)

    def test_missing_bookworm_consumer_is_refused_by_its_source_pin(self):
        consumer = CiFileLoading.CONSUMER
        tree = self.make_tree()
        (tree / consumer).unlink()
        code, output = self.run_stage(tree, '--check-ci-workflow')
        finding = 'release prebuilt archive consumer must be a regular source file'
        self.assertEqual(code, 1, output)
        self.assertEqual(output.splitlines(), [finding], output)

    def test_changed_bookworm_consumer_is_refused_by_its_source_pin(self):
        consumer = CiFileLoading.CONSUMER
        original = (ROOT / consumer).read_bytes()
        self.assertTrue(original.endswith(b'\n') and b'\r' not in original)
        tree = self.make_tree()
        (tree / consumer).write_bytes(original + b'# changed source\n')
        code, output = self.run_stage(tree, '--check-ci-workflow')
        finding = ('release prebuilt archive consumer differs from the reviewed full-library '
                   'native consumer source contract')
        self.assertEqual(code, 1, output)
        self.assertEqual(output.splitlines(), [finding], output)

    def test_changed_bookworm_helper_and_line_endings_are_refused_by_the_source_pin(self):
        original = (ROOT / self.HELPER).read_bytes()
        self.assertTrue(original.endswith(b'\n') and b'\r' not in original)
        for changed in (original + b'# changed source\n',
                        original.replace(b'\n', b'\r\n'), original[:-1] + b'\r'):
            with self.subTest(ending=changed[-40:]):
                tree = self.make_tree()
                (tree / self.HELPER).write_bytes(changed)
                code, output = self.run_stage(tree, '--check-ci-workflow')
                self.assertEqual(code, 1, output)
                self.assertIn('release prebuilt Bookworm helper differs from the reviewed', output)

    def test_the_combined_checker_takes_the_file_texts_as_stored(self):
        sources = [(ROOT / path).read_bytes().decode('utf-8') for path in CI_SOURCES]
        self.assertEqual(ci_workflow_findings(*sources), [])
        # The loaders now hand it CRLF files unchanged: every check but the
        # action-pin lint still has to read them as the LF text they always did.
        self.assertEqual(ci_workflow_findings(*(text.replace('\n', '\r\n') for text in sources)), [])

    def test_a_file_that_is_not_utf8_is_a_finding_not_a_crash(self):
        for name in (self.DOCS, '.github/workflows/release.yml',
                     '.github/actions/setup-live-curl/action.yml', self.CMAKE, self.HELPER):
            with self.subTest(name=name):
                self.assert_undecodable_is_a_finding(name, '--check-ci-workflow')

    def test_the_docs_stages_read_the_same_way(self):
        for flag in ('--check-docs-workflow', '--self-test-docs-workflow'):
            with self.subTest(flag=flag, kind='crlf'):
                code, output = self.run_stage(self.crlf_tree((self.DOCS, self.DOCS_POST)), flag)
                self.assertEqual(code, 0, output)
            for name in (self.DOCS, self.DOCS_POST):
                with self.subTest(flag=flag, name=name):
                    self.assert_undecodable_is_a_finding(name, flag)

    def test_the_runner_label_stage_reads_the_same_way(self):
        flag = '--check-actionlint-runner-labels'
        tree = self.crlf_tree([self.CONFIG, *self.workflow_sources()])
        code, output = self.run_stage(tree, flag)
        self.assertEqual(code, 0, output)
        self.assertIn('all literal self-hosted labels declared', output)
        for name in ('.github/workflows/ci.yml', self.CONFIG):
            with self.subTest(name=name):
                self.assert_undecodable_is_a_finding(name, flag)

    def test_reverting_the_loader_to_read_text_is_detected(self):
        changed = (ROOT / self.DOCS).read_bytes()[:-1] + b'\r'
        self.assert_bare_cr_refused(self.DOCS, changed)
        source = inspect.getsource(ci_preflight.read_ci_text)
        guard = 'data = path.read_bytes()\n'
        self.assertEqual(source.count(guard), 1)
        mutant = source.replace(
            guard, "data = path.read_text(encoding='utf-8').encode('utf-8')\n", 1)
        namespace = {}
        exec(compile(mutant, '<loader-reverted-to-read-text>', 'exec'),
             vars(ci_preflight), namespace)
        with mock.patch.object(ci_preflight, 'read_ci_text', namespace['read_ci_text']):
            with self.assertRaises(AssertionError):
                self.assert_bare_cr_refused(self.DOCS, changed)

    def test_dropping_the_lf_view_of_the_other_checks_is_detected(self):
        for flag, names in (('--check-ci-workflow', (self.CMAKE,)),
                            ('--check-docs-workflow', (self.DOCS, self.DOCS_POST)),
                            ('--check-actionlint-runner-labels',
                             (self.CONFIG, *self.workflow_sources()))):
            with self.subTest(flag=flag):
                code, output = self.run_stage(self.crlf_tree(names), flag)
                self.assertEqual(code, 0, output)
                with mock.patch.object(ci_preflight, '_universal_newlines', lambda text: text):
                    code, output = self.run_stage(self.crlf_tree(names), flag)
                self.assertEqual(code, 1, output)


class RunnerGroupAllowlist(unittest.TestCase):
    """Run the real entry point over copies of the tracked workflows and mirror."""

    REPOSITORY = 'pineforge-4pass/pineforge-engine'
    MIRROR = '.github/runner-group-allowlist.txt'
    PROTECTED_MIRROR = '.github/runner-group-15-allowlist.txt'

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.tree = Path(directory.name)
        self.workflows = self.tree / '.github/workflows'
        self.workflows.mkdir(parents=True)
        for path in sorted((ROOT / '.github/workflows').glob('*')):
            if path.suffix in ('.yml', '.yaml'):
                shutil.copyfile(path, self.workflows / path.name)
        self.mirror = self.tree / self.MIRROR
        shutil.copyfile(ROOT / self.MIRROR, self.mirror)
        self.protected_mirror = self.tree / self.PROTECTED_MIRROR
        shutil.copyfile(ROOT / self.PROTECTED_MIRROR, self.protected_mirror)

    def reference(self, name, repository=None):
        repository = self.REPOSITORY if repository is None else repository
        return f'{repository}/.github/workflows/{name}@refs/heads/main'

    def entries(self):
        return [line for line in self.mirror.read_text().splitlines()
                if line.strip() and not line.lstrip().startswith('#')]

    def write_entries(self, entries):
        self.mirror.write_text('\n'.join(entries) + '\n')

    def omit(self, *names):
        omitted = {self.reference(name) for name in names}
        self.assertTrue(omitted <= set(self.entries()))
        self.write_entries([line for line in self.entries() if line not in omitted])

    def run_stage(self, repository=REPOSITORY):
        argv = ['ci_preflight.py', '--check-runner-allowlist']
        if repository is not None:
            argv += ['--repository', repository]
        output = io.StringIO()
        with mock.patch.object(ci_preflight, 'ROOT', self.tree), \
             mock.patch.object(sys, 'argv', argv), \
             contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
            try:
                code = ci_preflight.main()
            except SystemExit as error:
                # On the previous implementation argparse returns 2 for the
                # absent stage. The regression asserts the actual policy row,
                # so an unrecognised flag can never count as a refusal.
                code = error.code
        return code, output.getvalue().splitlines()

    def missing(self, name, label):
        return (f'{name}: label "{label}" requires mirror line "{self.reference(name)}"; '
                'the org runner group must contain it before merge')

    @staticmethod
    def failures(lines):
        return [line for line in lines
                if not line.startswith(('advisory:', 'runner allowlist:'))]

    def change_docs_runner(self, runner, extra=''):
        path = self.workflows / 'docs-post.yml'
        original = (ROOT / '.github/workflows/docs-post.yml').read_text()
        changed = in_job(original, 'authz', f'    runs-on: {HOSTED_X86}\n',
                         f'    runs-on: {runner}\n' + extra)
        self.assertNotEqual(changed, original)
        path.write_text(changed)

    def assert_incident(self):
        code, lines = self.run_stage()
        self.assertEqual(self.failures(lines), [self.missing('docs-post.yml', GKE_2)], lines)
        self.assertEqual(code, 1, lines)

    def test_incident_docs_post_requires_its_exact_group_reference(self):
        # The group-14 mirror is empty and the hosted docs-post names no group label,
        # so the missing reference is clean; a retired GKE label reintroduced on its
        # authz job needs the exact reference again, and the exact reference admits it.
        self.assertEqual(self.entries(), [])
        code, lines = self.run_stage()
        self.assertEqual(self.failures(lines), [], lines)
        self.assertEqual(code, 0, lines)
        self.change_docs_runner(GKE_2)
        self.assert_incident()
        self.write_entries([self.reference('docs-post.yml')])
        code, lines = self.run_stage()
        self.assertEqual(self.failures(lines), [], lines)
        self.assertEqual(code, 0, lines)

    def test_the_same_real_docs_post_with_its_reference_is_clean(self):
        code, lines = self.run_stage()
        self.assertEqual(self.failures(lines), [], lines)
        self.assertEqual(code, 0, lines)
        self.assertNotIn(self.missing('docs-post.yml', GKE_2), lines)

    def test_pr_arm64_reuses_its_workflow_reference(self):
        workflow = self.workflows / 'gke-pr.yml'
        announce_compare_fixture_paths(workflow, self.mirror, *sorted(self.workflows.glob('*')))
        jobs = _jobs(workflow.read_text())
        self.assertIn('build-arm', jobs)
        self.assertEqual(ci_preflight._job_values(jobs['build-arm'], 'runs-on'), [HOSTED_ARM])
        code, lines = self.run_stage()
        self.assertEqual(code, 0, lines)
        self.assertEqual(self.failures(lines), [], lines)
        # The hosted arm64 image needs no group-14 entry. The retired arm64 scale set
        # on the same job needs gke-pr.yml's own reference again.
        workflow.write_text(in_job(workflow.read_text(), 'build-arm',
                                   runner_declaration(HOSTED_ARM), runner_declaration(GKE_ARM)))
        code, lines = self.run_stage()
        self.assertEqual(code, 1, lines)
        self.assertEqual(self.failures(lines), [self.missing('gke-pr.yml', GKE_ARM)], lines)
        self.write_entries([self.reference('gke-pr.yml')])
        code, lines = self.run_stage()
        self.assertEqual(code, 0, lines)
        self.assertEqual(self.failures(lines), [], lines)

    def test_reusable_workflow_needs_its_own_reference_even_when_caller_is_listed(self):
        # ci-post's one remaining reusable call is the subset parity (every CI round
        # fits 15 minutes; it no longer calls native-live.yml).
        workflow = (self.workflows / 'corpus-parity.yml').read_text()
        self.assertIn('workflow_call', ci_preflight._events(workflow))
        self.assertIn('uses: ./.github/workflows/corpus-parity.yml',
                      (self.workflows / 'ci-post.yml').read_text())
        # Its hosted jobs need no mirror line; its caller is listed on its own.
        self.write_entries([self.reference('ci-post.yml')])
        code, lines = self.run_stage()
        self.assertEqual(self.failures(lines), [], lines)
        self.assertEqual(code, 0, lines)
        # A retired scale set on the called subset job needs corpus-parity.yml's own
        # reference even though the listed caller already carries one.
        (self.workflows / 'corpus-parity.yml').write_text(
            in_job(workflow, 'corpus-parity-subset', runner_declaration(HOSTED_X86),
                   runner_declaration(GKE_8)))
        code, lines = self.run_stage()
        self.assertEqual(self.failures(lines), [self.missing('corpus-parity.yml', GKE_8)], lines)
        self.assertEqual(code, 1, lines)

    def test_post_sized_labels_need_exact_ref(self):
        code, lines = self.run_stage()
        self.assertEqual(self.failures(lines), [], lines)
        self.assertEqual(code, 0, lines)
        # Every ci-post job is hosted, so the empty mirror is clean. Each retired
        # scale set reintroduced on its former job needs ci-post.yml's reference.
        # expectation corrected: eight retired labels -> six, because kernel-only (GKE_16)
        # and build-debug (GKE_16_128) left ci-post; the smoke legs replace the build and
        # build-arm shard jobs and take their labels (every CI round fits 15 minutes).
        path = self.workflows / 'ci-post.yml'
        changed = path.read_text()
        retired = ((('authz', HOSTED_X86), GKE_2), (('preflight', HOSTED_X86), GKE_8),
                   ((NATIVE_X86_JOB, HOSTED_X86), GKE_32), (('smoke', HOSTED_X86), GKE_ONDEMAND_32),
                   (('sanitizers', HOSTED_X86), GKE_ONDEMAND_32_256),
                   (('smoke-arm', HOSTED_ARM), GKE_ARM))
        for (job, hosted), label in retired:
            changed = in_job(changed, job, runner_declaration(hosted), runner_declaration(label))
        path.write_text(changed)
        code, lines = self.run_stage()
        self.assertEqual(code, 1, lines)
        self.assertCountEqual(self.failures(lines), [
            self.missing('ci-post.yml', label) for _, label in retired])
        self.write_entries([self.reference('ci-post.yml')])
        code, lines = self.run_stage()
        self.assertEqual(code, 0, lines)
        self.assertEqual(self.failures(lines), [], lines)

    def test_matrix_include_and_axis_resolve_the_runner_in_a_real_workflow(self):
        label = 'gke-7cpu-14gb-arm64'
        for runner, matrix in (
                ('${{ matrix.runner }}',
                 '    strategy:\n      matrix:\n        include:\n'
                 f'          - runner: {label}\n'),
                ('${{ matrix.runner }}',
                 '    strategy:\n      matrix:\n'
                 f'        runner: [ubuntu-24.04, {label}]\n'),
                ('${{ matrix.platform.runner }}',
                 '    strategy:\n      matrix:\n        platform:\n'
                 f'          - os: ubuntu-24.04\n            runner: {label}\n'),
                ('${{ fromJSON(matrix.platform.runner) }}',
                 '    strategy:\n      matrix:\n        platform:\n'
                 '          - os: ubuntu-24.04\n'
                 f'            runner: \'["self-hosted","{label}"]\'\n')):
            with self.subTest(matrix=matrix):
                self.change_docs_runner(runner, matrix)
                code, lines = self.run_stage()
                self.assertEqual(self.failures(lines),
                                 [self.missing('docs-post.yml', label)], lines)
                self.assertEqual(code, 1, lines)

    def test_runner_sequences_expressions_and_environment_cannot_hide_labels(self):
        # The group-15 mirror lists only release.yml, so docs-post.yml has no reference.
        reference = self.reference('docs-post.yml')
        self.assertNotIn(reference, self.protected_mirror.read_text())
        label = 'gkp-7cpu-14gb-arm64'
        for runner, extra in (
                (label, ''),
                (f"'{label}'", ''),
                (f'["self-hosted", "{label}"]', ''),
                (f"[self-hosted, '{label}']", ''),
                (f'\n      - self-hosted\n      - {label}', ''),
                (f'\n      group: gke-runners\n      labels: [self-hosted, {label}]', ''),
                ("${{ '" + label + "' }}", ''),
                ('${{ env.RUNNER }}', f'    env:\n      RUNNER: {label}\n'),
                ('${{ matrix.runner }}',
                 '    strategy:\n      matrix:\n        include:\n'
                 f'          - runner: {label}\n'),
                ('${{ matrix.runner }}',
                 '    strategy:\n      matrix:\n        include:\n'
                 f'          - runner: [self-hosted, {label}]\n'),
                ('[self-hosted, "${{ matrix.runner }}"]',
                 '    strategy:\n      matrix:\n'
                 f'        runner: [{label}]\n'),
                ('${{ fromJSON(matrix.runner) }}',
                 '    strategy:\n      matrix:\n        include:\n'
                 f'          - runner: \'["self-hosted","{label}"]\'\n'),
                ("${{ github.event_name == 'push' && '" + label
                 + "' || 'ubuntu-24.04' }}", ''),
                ('gkp-${{ matrix.cpu }}cpu-${{ matrix.gb }}gb-${{ matrix.arch }}',
                 '    strategy:\n      matrix:\n        cpu: [7]\n'
                 '        gb: [14]\n        arch: [arm64]\n')):
            with self.subTest(runner=runner):
                self.change_docs_runner(runner, extra)
                code, lines = self.run_stage()
                # Only the hidden label needs the missing reference: the hosted docs-post
                # `build` job names no protected scale set of its own any more.
                self.assertCountEqual(self.failures(lines),
                                      [self.missing('docs-post.yml', label)], lines)
                self.assertEqual(code, 1, lines)

    def test_excluded_matrix_runners_do_not_require_membership(self):
        label = 'gke-7cpu-14gb-amd64'
        self.change_docs_runner(
            '${{ matrix.runner }}',
            '    strategy:\n      matrix:\n'
            f'        runner: [ubuntu-24.04, {label}]\n'
            f'        exclude:\n          - runner: {label}\n')
        code, lines = self.run_stage()
        self.assertEqual(self.failures(lines), [], lines)
        self.assertEqual(code, 0, lines)

    def test_workflow_environment_and_job_override_resolve_from_real_files(self):
        label = 'gke-7cpu-14gb-amd64'
        self.change_docs_runner('${{ env.RUNNER }}')
        path = self.workflows / 'docs-post.yml'
        original = path.read_text()
        path.write_text(original.replace('\njobs:\n',
                                         f'\nenv:\n  RUNNER: {label}\n\njobs:\n', 1))
        code, lines = self.run_stage()
        self.assertEqual(self.failures(lines), [self.missing('docs-post.yml', label)], lines)
        self.assertEqual(code, 1, lines)
        overridden = in_job(path.read_text(), 'authz', '    steps:\n',
                            '    env:\n      RUNNER: ubuntu-24.04\n    steps:\n')
        self.assertNotEqual(overridden, path.read_text())
        path.write_text(overridden)
        code, lines = self.run_stage()
        self.assertEqual(self.failures(lines), [], lines)
        self.assertEqual(code, 0, lines)

    def test_unresolved_runner_is_refused_even_with_a_mirror_entry(self):
        self.write_entries([self.reference('docs-post.yml')])
        self.change_docs_runner('${{ needs.choose.outputs.runner }}')
        code, lines = self.run_stage()
        self.assertIn('docs-post.yml: job authz runs-on cannot be resolved from literal '
                      'labels, env or a static matrix', lines)
        self.assertEqual(code, 1, lines)

    def test_unused_environment_and_matrix_values_are_not_runner_labels(self):
        path = self.workflows / 'ci.yml'
        original = path.read_text()
        changed = in_job(original, 'authz', '    steps:\n',
                         f'    env:\n      UNUSED_RUNNER: {GKE_2}\n'
                         '    strategy:\n      matrix:\n'
                         f'        unused_runner: [{GKE_2}]\n    steps:\n')
        self.assertNotEqual(changed, original)
        path.write_text(changed)
        code, lines = self.run_stage()
        self.assertEqual(self.failures(lines), [], lines)
        self.assertEqual(code, 0, lines)

    def test_hosted_and_pf_gcp_workflows_need_no_mirror_entry(self):
        path = self.workflows / 'ci.yml'
        original = path.read_text()
        self.assertNotIn(self.reference('ci.yml'), self.mirror.read_text())
        for runner in ('ubuntu-24.04', LEGACY_PR_RUNNER):
            with self.subTest(runner=runner):
                path.write_text(in_job(original, 'authz', '    runs-on: ubuntu-24.04\n',
                                       f'    runs-on: {runner}\n'))
                code, lines = self.run_stage()
                self.assertEqual(self.failures(lines), [], lines)
                self.assertEqual(code, 0, lines)

    def test_real_tree_mirrors_hold_only_the_unchanged_release_workflow(self):
        # expectation corrected: release-only group 15 -> empty, because both
        # artifact builds use hosted runners. Restored legacy routing still
        # requires its own workflow/ref entry.
        self.assertEqual(self.entries(), [])
        self.assertEqual([line for line in self.protected_mirror.read_text().splitlines()
                          if line.strip() and not line.lstrip().startswith('#')], [])
        code, lines = self.run_stage(repository=None)
        self.assertEqual(code, 0, lines)
        self.assertEqual(self.failures(lines), [], lines)
        self.assertEqual(ci_preflight.RUNNER_ALLOWLIST_REPOSITORY, self.REPOSITORY)
        self.assertEqual([line for line in lines if line.startswith('advisory:')], [])
        release = self.workflows / 'release.yml'
        release.write_text(hosted_matrix_release_workflow(release.read_text()))
        code, lines = self.run_stage()
        self.assertEqual(code, 1, lines)
        self.assertCountEqual(self.failures(lines), [
            self.missing('release.yml', GKP_OD_PREBUILT)])
        self.protected_mirror.write_text(self.reference('release.yml') + '\n')
        code, lines = self.run_stage()
        self.assertEqual(code, 0, lines)
        self.assertEqual(self.failures(lines), [])

    def test_stray_mirror_lines_are_only_advisories(self):
        # A listed workflow with no group label, and a listed file that is gone, are
        # advisory only: they never fail the stage, but each is reported by name.
        self.write_entries(sorted([self.reference('ci.yml'),
                                   self.reference('corpus-parity-subset.yml')]))
        code, lines = self.run_stage()
        self.assertEqual(code, 0, lines)
        self.assertEqual(self.failures(lines), [], lines)
        self.assertEqual([line for line in lines if line.startswith('advisory:')], [
            f'advisory: ci.yml: mirror line "{self.reference("ci.yml")}" has no gke/gkp job',
            'advisory: corpus-parity-subset.yml: mirror line "'
            + self.reference('corpus-parity-subset.yml') + '" names a missing workflow file',
        ])

    def test_malformed_mirror_line_is_its_own_finding(self):
        line = self.reference('docs-post.yml').replace('/.github/workflows/', '/workflows/')
        self.write_entries(sorted([*self.entries(), line]))
        code, lines = self.run_stage()
        self.assertEqual(self.failures(lines),
                         [f'{self.MIRROR}: malformed mirror line "{line}"'], lines)
        self.assertEqual(code, 1, lines)

    def test_other_ref_is_its_own_finding(self):
        line = self.reference('docs-post.yml').replace('refs/heads/main', 'refs/heads/topic')
        self.write_entries(sorted([*self.entries(), line]))
        code, lines = self.run_stage()
        self.assertEqual(self.failures(lines),
                         [f'{self.MIRROR}: ref must be refs/heads/main: "{line}"'], lines)
        self.assertEqual(code, 1, lines)

    def test_duplicate_mirror_line_is_its_own_finding(self):
        # The real group-14 mirror is empty, so the duplicate is written explicitly.
        line = self.reference('docs-post.yml')
        self.write_entries([line, line])
        code, lines = self.run_stage()
        self.assertEqual(self.failures(lines),
                         [f'{self.MIRROR}: duplicate mirror line "{line}"'], lines)
        self.assertEqual(code, 1, lines)

    def test_other_repository_is_its_own_finding(self):
        line = self.reference('docs-post.yml', 'outside/engine')
        self.write_entries(sorted([*self.entries(), line]))
        code, lines = self.run_stage()
        self.assertEqual(self.failures(lines),
                         [f'{self.MIRROR}: line is for another repository "{line}"'], lines)
        self.assertEqual(code, 1, lines)

    def test_unsorted_mirror_is_its_own_finding(self):
        # Two valid lines in reverse order: the real mirror is empty, so none exists to reverse.
        self.write_entries([self.reference('native-live.yml'), self.reference('ci-post.yml')])
        code, lines = self.run_stage()
        self.assertEqual(self.failures(lines),
                         [f'{self.MIRROR}: mirror entries must be sorted'], lines)
        self.assertEqual(code, 1, lines)

    def test_missing_mirror_file_is_its_own_finding(self):
        self.mirror.rename(self.mirror.with_suffix('.saved'))
        code, lines = self.run_stage()
        self.assertEqual(self.failures(lines), [f'{self.MIRROR}: mirror file is missing'], lines)
        self.assertEqual(code, 1, lines)

    def test_comments_and_blank_lines_do_not_affect_mirror_order(self):
        entries = [self.reference('ci-post.yml'), self.reference('native-live.yml')]
        self.mirror.write_text('# Live group entries\n\n' + '\n\n# next\n'.join(entries) + '\n')
        code, lines = self.run_stage()
        self.assertEqual(self.failures(lines), [], lines)
        self.assertEqual(code, 0, lines)

    def test_repository_identity_must_be_known_and_the_argument_is_used(self):
        for repository in ('', 'unknown', 'owner/repo/extra'):
            with self.subTest(repository=repository):
                code, lines = self.run_stage(repository)
                self.assertEqual(self.failures(lines),
                                 [f'{mirror}: cannot derive repository identity '
                                  '(expected owner/repo)'
                                  for mirror in (self.MIRROR, self.PROTECTED_MIRROR)], lines)
                self.assertEqual(code, 1, lines)
        self.write_entries([self.reference('ci-post.yml')])
        entries = self.entries()
        self.write_entries([line.replace(self.REPOSITORY + '/', 'other/engine/', 1)
                            for line in entries])
        self.protected_mirror.write_text(self.protected_mirror.read_text().replace(
            self.REPOSITORY + '/', 'other/engine/'))
        code, lines = self.run_stage(repository='other/engine')
        self.assertEqual(self.failures(lines), [], lines)
        self.assertEqual(code, 0, lines)

    def test_workflow_file_reference_matching_is_case_sensitive(self):
        self.change_docs_runner(GKE_2)
        self.write_entries([self.reference('DOCS-POST.yml')])
        self.assert_incident()

    def mutant(self, before, after):
        source = inspect.getsource(ci_preflight.runner_allowlist_findings)
        self.assertEqual(source.count(before), 1)
        namespace = dict(vars(ci_preflight))
        exec(compile(source.replace(before, after, 1), '<runner-allowlist-mutant>', 'exec'),
             namespace)
        return namespace['runner_allowlist_findings']

    def test_removing_the_missing_reference_check_breaks_the_incident_control(self):
        self.change_docs_runner(GKE_2)
        self.assert_incident()
        mutant = self.mutant('if reference not in entries:', 'if False:')
        with mock.patch.object(ci_preflight, 'runner_allowlist_findings', mutant):
            with self.assertRaises(AssertionError):
                self.assert_incident()

    def test_case_insensitive_reference_matching_breaks_the_case_control(self):
        self.change_docs_runner(GKE_2)
        self.write_entries([self.reference('DOCS-POST.yml')])
        self.assert_incident()
        mutant = self.mutant(
            'if reference not in entries:',
            'if reference.lower() not in {entry.lower() for entry in entries}:')
        with mock.patch.object(ci_preflight, 'runner_allowlist_findings', mutant):
            with self.assertRaises(AssertionError):
                self.assert_incident()

    def test_skipping_workflow_call_files_breaks_the_reusable_control(self):
        self.test_reusable_workflow_needs_its_own_reference_even_when_caller_is_listed()
        mutant = self.mutant(
            'for name, workflow in sorted(workflows.items()):',
            'for name, workflow in sorted(workflows.items()):\n'
            "        if 'workflow_call' in (_events(workflow) or set()):\n"
            '            continue')
        with mock.patch.object(ci_preflight, 'runner_allowlist_findings', mutant):
            with self.assertRaises(AssertionError):
                code, lines = self.run_stage()
                self.assertEqual(self.failures(lines),
                                 [self.missing('corpus-parity.yml', GKE_8)], lines)
                self.assertEqual(code, 1, lines)

    def test_stage_is_binding_fast_parallel_and_its_real_result_is_in_the_summary(self):
        plan = check_commands(ROOT, tier='fast')
        self.assertIn('runner-allowlist', [entry[0] for entry in plan])
        entry = next(entry for entry in plan if entry[0] == 'runner-allowlist')
        self.assertEqual(entry, ('runner-allowlist', [
            sys.executable, str(ROOT / 'scripts/ci_preflight.py'),
            '--check-runner-allowlist',
        ]))
        self.assertIs(entry.parallel, True)
        self.assertNotIn('runner-allowlist',
                         [entry[0] for entry in check_commands(ROOT, tier='slow')])
        output = self.tree / 'preflight-logs'
        with contextlib.redirect_stdout(io.StringIO()):
            code = run_checks([entry], output, source=ROOT)
        summary = json.loads((output / 'preflight-summary.json').read_text())
        self.assertEqual(code, 0, summary)
        self.assertEqual([(row['name'], row['status'], row['exitCode'], row['advisory'])
                          for row in summary['stages']],
                         [('runner-allowlist', 'passed', 0, False)])
        log = (output / 'runner-allowlist.log').read_text()
        self.assertIn('runner allowlist: all gke/gkp workflow references declared', log)
        self.assertNotIn('advisory:', log)

    def test_complete_stage_inventory_and_tier_counts(self):
        expected = [
            'shellcheck-version', 'actionlint-runner-labels', 'runner-allowlist', 'workflow-lint',
            'ci-workflow-contract', 'docs-workflow-contract', 'docs-workflow-contract-tests',
            'source-guard-c-abi', 'source-guard-native-source', 'source-guard-broker-hash',
            'source-guard-pending-mirror', 'source-guard-native-versions',
            'source-guard-native-c-surface', 'source-guard-aggregate-versions',
            'source-guard-adapter-spec-shadowing', 'source-guard-dangling-comment-names',
            'source-guard-run-failure-codes', 'source-guard-run-failure-diff',
            'source-guard-selected-window-ownership',
            'abi-pin-guard',
            'source-guard-cr150-source-bounds',
            'cr150-source-gate-tests', 'rng-draw-order-tests', 'rng-draw-order', 'verifier-tests',
            'preflight-tests', 'unittest-shards-tests', 'verifier-paths-tests',
            'native-c-surface-tests', 'native-x86-release-tests', 'kernel-residuals-tests',
            'corpus-parity-identity-tests', 'macos-parity-tests',
            'seeded-risk-experiment-tests',
            'verify-corpus-metrics-tests', 'verify-corpus-money-tests', 'verify-corpus-limits-tests',
            'corpus-parity-subset-cover-tests', 'corpus-sha-validation-tests',
            'corpus-gitlink-result-tests', 'corpus-file-digest-tests',
            'corpus-admission-variant-tests', 'report-schema-key-tests',
            'selected-window-ownership-tests', 'report-outputs-key-tests', 'run-strategy-trade-reasons-tests',
            'run-strategy-settings-source-tests', 'run-strategy-options-tests',
            'run-strategy-feed-options-tests', 'run-strategy-request-calendars-tests',
            'release-version-tests',
            'release-gate-tests', 'rerun-preempted-tests', 'prebuilt-bookworm-tests', 'prebuilt-glibc-tests',
            'run-failure-diff-tests', 'run-json-harness-tests', 'promote-guard-lookup-tests',
            'docs-only-tests', 'design-inventory-tests', 'design-inventory',
            'detached-comments-tests', 'detached-comments', 'native-tempdir-tests',
            'dangling-comment-names-tests', 'doc-anchors-tests', 'doc-anchors',
            'doc-lint-tests', 'doc-lint', 'public-role-words-tests', 'public-role-words',
            'public-text-added-tests', 'public-text-added',
            'kernel-seam-rows-tests', 'kernel-seam-rows', 'doc-pine-coverage',
            'doc-pine-coverage-tests', 'duplicate-test-names-tests', 'duplicate-test-names',
            'weak-strategy-names-tests', 'weak-strategy-names',
            'kernel-registrations-tests', 'kernel-registrations',
        ]
        self.assertEqual(
            {entry[0]: entry[1] for entry in check_commands(ROOT, env={})}[
                'native-x86-release-tests'],
            [sys.executable, str(ROOT / 'scripts/test_ci_native_x86_release.py')])
        with mock.patch.object(ci_preflight.sys, 'platform', 'linux'):
            self.assertEqual([entry[0] for entry in check_commands(ROOT, env={})], expected)
            # main() prepends actionlint-version to all/fast/github-only.
            # expectation corrected: 71 -> 73, 66 -> 68, 7 -> 9 and 64 -> 66,
            # because both added-text stages run in the full and reduced tiers.
            # expectation corrected: 73 -> 74, 68 -> 69 and 66 -> 67, because
            # the abi-pin-guard stage runs in the full and fast tiers.
            # expectation corrected: 74 -> 75 and 4 -> 5, because the
            # promote-guard-lookup-tests stage runs in the full and slow tiers.
            # expectation corrected: 75 -> 77, 69 -> 70, 5 -> 6 and 67 -> 68,
            # because retired-test-sources runs in full/fast and
            # retired-test-sources-tests runs in full/slow.
            # expectation corrected: 77 -> 79 and 70 -> 72 (68 -> 70 off Linux),
            # because verify-corpus-metrics-tests and verify-corpus-money-tests
            # run in the full and fast tiers.
            # expectation corrected: 77 -> 78 and 70 -> 71 (68 -> 69 off Linux),
            # because run-strategy-settings-source-tests runs in the full and
            # fast tiers.
            # Corpus limits and both strategy option suites run on every platform.
            # seeded-risk-experiment-tests runs in the full and fast tiers: full 82, fast 75 (73 off Linux).
            # expectation corrected: 82 -> 83, 75 -> 76 and 73 -> 74, because
            # the request calendar tests run in the full and fast tiers.
            # expectation corrected: 83 -> 85, 76 -> 78 and 74 -> 76, because
            # both weak strategy name stages run in the full and fast tiers.
            # expectation corrected: 85 -> 87, 78 -> 80 and 76 -> 78, because
            # both kernel registration stages run in the full and fast tiers.
            # expectation corrected: 87 -> 86, 80 -> 79 and 78 -> 77, because
            # the schema check of the log of admitted orders went with that log.
            # expectation corrected: 86 -> 85, 79 -> 78 and 77 -> 76, because
            # the check of the cancellation receipt went with that receipt.
            # expectation corrected: 85 -> 83, 78 -> 77, 6 -> 5 and 76 -> 75,
            # because the guard for retired test files went with those files.
            # expectation corrected: 83 -> 84, 77 -> 78 and 75 -> 76, because the
            # tests of the Mac comparison run in the full and fast tiers.
            self.assertEqual(len(expected) + 1, 84)
            self.assertEqual(len(check_commands(ROOT, tier='fast')), 78)
            self.assertEqual(len(check_commands(ROOT, tier='slow')), 5)
            self.assertEqual(len(check_commands(ROOT, tier='github-only')), 9)
        for platform in ('darwin', 'win32'):
            with mock.patch.object(ci_preflight.sys, 'platform', platform):
                expected_platform = [name for name in expected
                                     if name not in ('prebuilt-bookworm-tests', 'prebuilt-glibc-tests')]
                self.assertEqual([entry[0] for entry in check_commands(ROOT, env={})],
                                 expected_platform)
                self.assertEqual(len(check_commands(ROOT, tier='fast')), 76)


class PrebuiltGlibcRegistration(unittest.TestCase):
    NAME = 'prebuilt-glibc-tests'

    def entry(self, source, output, tier='fast', *, plan=None):
        plan = check_commands(source, output, tier=tier) if plan is None else plan
        entries = [entry for entry in plan if entry[0] == self.NAME]
        self.assertEqual(entries, [(self.NAME, [
            sys.executable, '-B', str(source / 'scripts/test_check_prebuilt_glibc.py'),
            '--scratch-root', str(output), '-v',
        ])])
        return entries[0]

    def test_linux_fast_all_command_and_platform_contract(self):
        output = ROOT / 'build-ci-preflight'
        with mock.patch.object(ci_preflight.sys, 'platform', 'linux'):
            for tier in ('fast', 'all'):
                entry = self.entry(ROOT, output, tier)
                # Removal, duplicate registration, a filtered suite, wrong
                # scratch, and advisory status must all break the same oracle.
                for wrong in ([], [entry, entry], [(self.NAME, entry[1][:-1])],
                              [(self.NAME, [*entry[1], 'RealArtifacts.test_older_numeric_versions_are_accepted'])],
                              [(self.NAME, [*entry[1][:-2], '/missing-scratch', '-v'])],
                              [(*entry, True)]):
                    with self.subTest(tier=tier, wrong=wrong), self.assertRaises(AssertionError):
                        self.entry(ROOT, output, tier, plan=wrong)
            for tier in ('slow', 'github-only'):
                self.assertNotIn(self.NAME, dict(check_commands(ROOT, tier=tier)))
        for platform in ('darwin', 'win32'):
            with mock.patch.object(ci_preflight.sys, 'platform', platform):
                self.assertNotIn(self.NAME, dict(check_commands(ROOT)))

    @unittest.skipUnless(sys.platform.startswith('linux'),
                         'real GNU ELF fixtures require Linux cc/ar/readelf; Darwin emits Mach-O')
    def test_registered_full_collection_and_planted_assertion_propagate(self):
        script = ROOT / 'scripts/test_check_prebuilt_glibc.py'
        ids = discover_test_ids(script)
        names = {test_id.rsplit('.', 1)[-1] for test_id in ids}
        # expectation corrected: 33 -> 35, because the ancestor-entry and
        # inode-replacement controls extend the complete existing collection.
        # expectation corrected: 35 -> 43, because the released-baseline
        # comparison controls extend the complete existing collection.
        self.assertEqual(len(ids), 43)
        self.assertEqual(len(names), 43)
        self.assertTrue({'test_ancestor_entry_added_between_stat_and_open_is_accepted',
                         'test_ancestor_inode_replaced_between_stat_and_open_is_refused',
                         'test_version_policy_mutation_breaks_real_rejection_assertion',
                         'test_isoc23_policy_mutation_breaks_real_rejection_assertion',
                         'test_staged_tree_above_released_baseline_is_refused',
                         'test_baseline_policy_mutation_breaks_real_rejection_assertion'} <= names)
        area = Path(tempfile.mkdtemp(prefix='prebuilt-glibc-registration-'))
        print(f'prebuilt GLIBC registration evidence: {area}', flush=True)
        mutant_root = area / 'mutant'
        (mutant_root / 'scripts').mkdir(parents=True)
        text = script.read_text()
        needle = 'self.assertEqual(records[-1]["archive_members"], 3)'
        self.assertEqual(text.count(needle), 1)
        (mutant_root / 'scripts' / script.name).write_text(text.replace(needle, needle[:-2] + '4)', 1))
        shutil.copyfile(ROOT / 'scripts/check_prebuilt_glibc.py',
                        mutant_root / 'scripts/check_prebuilt_glibc.py')
        for source, expected_code in ((ROOT, 0), (mutant_root, 1)):
            output = area / ('fixed-logs' if expected_code == 0 else 'mutant-logs')
            self.assertFalse(output.exists())
            entry = self.entry(source, output)
            with contextlib.redirect_stdout(io.StringIO()):
                code = run_checks([entry], output, source=source)
            summary = json.loads((output / 'preflight-summary.json').read_text())
            log = (output / (self.NAME + '.log')).read_text()
            self.assertEqual(code, expected_code, log)
            self.assertEqual([(row['name'], row['status'], row['exitCode'], row['advisory'])
                              for row in summary['stages']],
                             [(self.NAME, 'passed' if expected_code == 0 else 'failed',
                               expected_code, False)])
            rows = re.findall(r'^(test_\w+) \([^\n]+\) \.\.\. (ok|FAIL)$', log, re.MULTILINE)
            self.assertEqual(sorted(name for name, _ in rows), sorted(names), log)
            self.assertRegex(log, r'Ran 43 tests in ')
            failed = [name for name, status in rows if status == 'FAIL']
            self.assertEqual(failed, [] if expected_code == 0 else
                             ['test_complete_inventory_members_spaces_and_content_identity'])
            if expected_code:
                self.assertIn('AssertionError: 3 != 4', log)
                self.assertIn('FAILED (failures=1)', log)
                with self.assertRaises(AssertionError):
                    self.assertEqual(code, 0, log)


class PreflightFailures(unittest.TestCase):
    def gke(self):
        return (ROOT / '.github/workflows/gke-pr.yml').read_text()

    def test_inline_pr_subset_keeps_its_real_unconditional_subset_command(self):
        original = self.gke()
        self.assertEqual(gke_admit_workflow_findings(original), [])
        job = 'corpus-parity-subset'
        step = 'Check TradingView parity over the pull-request subset'
        command = f'run: JOBS={CORES} ./scripts/check_corpus_parity.sh --subset'
        finding = ('gke-pr.yml corpus-parity-subset must run its unconditional '
                   'inline subset command')
        for before, after in (
                (command, command.removesuffix(' --subset')),
                (command, 'run: echo parity'),
                (command, command.replace(f'JOBS={CORES}', 'JOBS=4')),
                ('        run:', '        if: false\n        run:'),
                ('        run:', '        continue-on-error: true\n        run:')):
            with self.subTest(mutation=after):
                changed = in_step(original, job, step, before, after)
                self.assertNotEqual(changed, original)
                self.assertIn(finding, gke_admit_workflow_findings(changed))

    def gke_mutated_findings(self, job, before, after):
        original = self.gke()
        changed = in_job(original, job, before, after)
        self.assertNotEqual(changed, original, 'the mutation must change the input')
        others = {**self.other_sources(), 'gke-pr.yml': changed}
        return ci_workflow_findings(*self.ci_sources(), others=others)

    def ci_sources(self):
        return [(ROOT / path).read_text() for path in CI_SOURCES]

    def other_sources(self):
        """Every other workflow file, by name: ci_workflow_findings' ``others``."""
        named = {Path(path).name for path in CI_SOURCES}
        workflows = {path.name: path.read_text()
                     for path in sorted((ROOT / '.github/workflows').iterdir())
                     if path.suffix in ('.yml', '.yaml') and path.name not in named}
        # Preserve every existing matrix mutation target after the source split.
        workflows['release.yml'] = hosted_matrix_release_workflow(workflows['release.yml'])
        return workflows

    def workflow_sources(self, *, legacy_release=False):
        workflows = {Path(path).name: contents
                     for path, contents in zip(CI_SOURCES, self.ci_sources())
                     if path.endswith(('.yml', '.yaml'))} | self.other_sources()
        if legacy_release:
            workflows['release.yml'] = legacy_release_workflow(workflows['release.yml'])
        return workflows

    def light_workflows(self):
        """The requested routing fixture, also constructible from main's workflows."""
        workflows = self.workflow_sources()
        for name, jobs in LIGHT_JOB_IDS.items():
            for job in jobs:
                actual, = ci_preflight._job_values(_jobs(workflows[name])[job],
                                                   'runs-on', unquote=False)
                workflows[name] = in_job(workflows[name], job, f'    runs-on: {actual}\n',
                                         runner_declaration(EXPECTED_LIGHT_GKE_JOBS.get(
                                             name, {}).get(job, 'ubuntu-24.04')))
        return workflows

    def test_light_jobs_accept_exactly_the_requested_routing(self):
        workflows = self.light_workflows()
        # CI 1 + admission 3 + post 3 + parity 1 + docs 3 + rerun 1 + native 3 + probe 1.
        # expectation corrected: 20 -> 16, because ci-post.yml's four leg aggregates
        # (build-release-gate, build-debug-gate, sanitizers-gate, kernel-only-gate) went
        # with their shard matrices: post keeps authz, changes and build-gate.
        self.assertEqual(sum(map(len, LIGHT_JOB_IDS.values())), 16)
        self.assertEqual(ci_preflight.runner_findings(workflows), [])
        self.assertEqual(ci_preflight.workflow_fleet_findings(workflows), [])
        for name in ('corpus-parity.yml', 'docs.yml', 'docs-post.yml'):
            self.assertEqual(gated_workflow_findings(workflows[name], name), [])
        for name, jobs in LIGHT_JOB_IDS.items():
            for job in jobs:
                self.assertEqual(ci_preflight._job_values(_jobs(self.workflow_sources()[name])[job],
                                                         'runs-on'),
                                 [EXPECTED_LIGHT_GKE_JOBS.get(name, {}).get(job, 'ubuntu-24.04')])

    def test_light_jobs_refuse_vm_labels_unlisted_images_arrays_and_fallbacks(self):
        workflows = self.light_workflows()
        self.assertEqual(ci_preflight.runner_findings(workflows), [])
        for name, jobs in LIGHT_JOB_IDS.items():
            for job in jobs:
                expected = EXPECTED_LIGHT_GKE_JOBS.get(name, {}).get(job, 'ubuntu-24.04')
                for runner in (LEGACY_PR_RUNNER, GKE_2, GKE_4, GKP_2, RELEASE_RUNNER, HOSTED_ARM,
                               'ubuntu-latest',
                               'ubuntu-22.04', 'macos-26', 'ubuntu-22.04-arm', 'pf-linux-x64-16',
                               '["ubuntu-24.04"]', "'[\"ubuntu-24.04\"]'",
                               '["self-hosted","pf-ci","pf-ci-x64"]',
                               '["self-hosted","pf-ci","pf-ci-x64-16"]',
                               '["self-hosted","pf-ci","pf-ci-release"]',
                               "${{ github.event_name == 'pull_request' && 'ubuntu-24.04' || 'ubuntu-latest' }}"):
                    if runner == expected:
                        continue
                    with self.subTest(workflow=name, job=job, runner=runner):
                        changed = in_job(workflows[name], job, f'    runs-on: {expected}\n',
                                         f'    runs-on: {runner}\n')
                        self.assertNotEqual(changed, workflows[name])
                        findings = ci_preflight.runner_findings({**workflows, name: changed})
                        self.assertIn(f'{name} job {job} must run on {expected}'
                                      f'{hosted_suffix(name, job)}', findings)

    def test_light_job_metadata_cannot_replace_the_hosted_pin(self):
        workflows = self.light_workflows()
        self.assertEqual(ci_preflight.runner_findings(workflows), [])
        for name in ('ci-post.yml',):
            for job in ('changes', 'build-gate'):
                expected = EXPECTED_LIGHT_GKE_JOBS.get(name, {}).get(job, 'ubuntu-24.04')
                env = ci_preflight._job_block(_jobs(workflows[name])[job], 'env')
                marker, = [line + '\n' for line in env if 'PF_CI_LABELS:' in line]
                for replacement in ('', f"      PF_CI_LABELS: '{LEGACY_PR_RUNNER}'\n",
                                    f"      PF_CI_LABELS: '{GKP_2}'\n",
                                    f"      PF_CI_LABELS: '{RELEASE_RUNNER}'\n"):
                    with self.subTest(workflow=name, job=job, metadata=replacement):
                        changed = in_job(workflows[name], job, marker, replacement)
                        self.assertEqual(ci_preflight.runner_findings({**workflows, name: changed}), [])
                        # The routing metadata is not a scheduler input: a retired runner
                        # on the job is refused whatever the metadata says.
                        changed = in_job(changed, job, f'    runs-on: {expected}\n',
                                         f'    runs-on: {GKE_2}\n')
                        self.assertIn(f'{name} job {job} must run on {expected}'
                                      f'{hosted_suffix(name, job)}',
                                      ci_preflight.runner_findings({**workflows, name: changed}))

    def gcp_sites(self):
        """Keep the 18 admitted sites, including the synthetic isolated release form."""
        workflows = self.workflow_sources(legacy_release=True)
        routes = ci_preflight.workflow_event_routes(workflows)
        for name, workflow in workflows.items():
            workflow_fleet = ('main' if name in ci_preflight.RELEASE_JOB_RUNNERS else
                              'post' if routes[name] & {'push', 'schedule', 'workflow_dispatch'} else 'pr')
            for job, body in _jobs(workflow).items():
                if ci_preflight._job_values(body, 'uses'):
                    continue
                gke = EXPECTED_GKE_JOBS.get(name, {}).get(job)
                gkp = EXPECTED_GKP_JOBS.get(name, {}).get(job)
                if (not gke and not gkp and job in ci_preflight.HOSTED_JOB_RUNNERS.get(name, {})
                        or ci_preflight.RELEASE_JOB_RUNNERS.get(name, {}).get(job) == 'ubuntu-24.04'):
                    continue  # Hosted jobs have independent literal pins and mutation controls.
                # A site is an exact-pinned job: the hosted per-job pins (class 'gke', the
                # historical table name) or release.yml's protected pins (class 'gkp').
                # PR_RUNNER and POST_RUNNER are the same hosted image now, so the old
                # pr/post classes cannot tell a site apart and are no longer derived here.
                fixed_runner = ci_preflight.RELEASE_JOB_RUNNERS.get(name, {}).get(job)
                fleet = 'gke' if gke else 'gkp' if gkp else workflow_fleet
                runner = site_runner(name, job, fleet)
                if (name, job) == ('release.yml', 'prebuilt'):
                    yield name, job, fleet, f'            runner: {PREBUILT_RUNNER}\n', RELEASE_MATRIX_FINDING
                    continue
                value, = ci_preflight._job_values(body, 'runs-on', unquote=False)
                finding = f'{name} job {job} must run on {runner}'
                if fixed_runner is not None:
                    # Only release.yml still pins a fixed isolated runner here: the
                    # probe and promotion jobs are hosted and skipped above.
                    finding += ' (isolated release)'
                yield name, job, fleet, runner_declaration(value), finding

    def routed_file_findings(self, name, job, before, after):
        workflows = self.workflow_sources(legacy_release=True)
        changed = in_job(workflows[name], job, before, after)
        self.assertNotEqual(changed, workflows[name], 'the mutation must change the input')
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / name
            path.write_text(changed)
            workflows[name] = path.read_text()
            return ci_preflight.runner_findings(workflows)

    def mutated_file_findings(self, index, job, before, after):
        """Write a mutation, then let the contract consume the file read back."""
        sources = self.ci_sources()
        changed = in_job(sources[index], job, before, after)
        self.assertNotEqual(changed, sources[index], 'the mutation must change the input')
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / Path(CI_SOURCES[index]).name
            path.write_text(changed)
            sources[index] = path.read_text()
            return ci_workflow_findings(*sources, others=self.other_sources())

    def assert_gated_mutation(self, index, job, before, after, finding):
        """The direct pin and CI's contract must both read and refuse the mutation."""
        sources = self.ci_sources()
        changed = in_job(sources[index], job, before, after)
        self.assertNotEqual(changed, sources[index], 'the mutation must change the input')
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / Path(CI_SOURCES[index]).name
            path.write_text(changed)
            sources[index] = path.read_text()
            self.assertIn(finding, gated_workflow_findings(sources[index], path.name))
            self.assertIn(finding, ci_workflow_findings(*sources, others=self.other_sources()))

    def test_pool_jobs_reject_hosted_runners_and_fallbacks_from_mutated_files(self):
        self.assertEqual(ci_workflow_findings(*self.ci_sources(), others=self.other_sources()), [])
        for index in (0, 1, 4, 5, 6, 7):
            name = Path(CI_SOURCES[index]).name
            routes = ci_preflight.workflow_event_routes(self.workflow_sources())
            runner = POST_RUNNER if routes[name] & {'push', 'schedule', 'workflow_dispatch'} else PR_RUNNER
            for job in JOB_COMMANDS[name]:
                if job in LIGHT_JOB_IDS.get(name, ()):
                    self.assertEqual(ci_preflight._job_values(_jobs(self.ci_sources()[index])[job],
                                                             'runs-on'),
                                     [EXPECTED_LIGHT_GKE_JOBS.get(name, {}).get(job, 'ubuntu-24.04')])
                    continue
                actual, = ci_preflight._job_values(_jobs(self.ci_sources()[index])[job],
                                                   'runs-on', unquote=False)
                marker = runner_declaration(actual)
                pinned_runner = EXPECTED_GKE_JOBS.get(name, {}).get(
                    job, EXPECTED_GKP_JOBS.get(name, {}).get(job, runner))
                finding = f'{name} job {job} must run on {pinned_runner}{hosted_suffix(name, job)}'
                # A job pinned only through the hosted table accepts a quoted scalar:
                # YAML quoting does not change its label. The exact-pin jobs refuse it.
                quoted = [] if hosted_suffix(name, job) else ["'" + pinned_runner + "'"]
                for replacement in ('ubuntu-24.04', 'ubuntu-latest', 'ubuntu-22.04',
                                    GKE_ONDEMAND_32, LEGACY_PR_RUNNER,
                                    'pf-linux-x64-64' if actual == 'pf-linux-x64-16' else 'pf-linux-x64-16',
                                    *quoted,
                                    "${{ fromJSON('" + pinned_runner + "') || 'ubuntu-24.04' }}"):
                    if replacement == actual:
                        continue  # The pin itself is not a mutation.
                    with self.subTest(workflow=name, job=job, runner=replacement):
                        findings = self.mutated_file_findings(index, job, marker,
                                                              runner_declaration(replacement))
                        self.assertIn(finding, findings)
        for replacement in ("'ubuntu-24.04'", "'" + '["ubuntu-24.04"]' + "'",
                            "${{ fromJSON('ubuntu-24.04') || 'ubuntu-24.04' }}",
                            GKE_PR_32, LEGACY_PR_RUNNER, HOSTED_ARM):
            with self.subTest(matrix_runner=replacement):
                findings = self.gke_mutated_findings(
                    'build', runner_declaration(HOSTED_X86), runner_declaration(replacement))
                self.assertIn(f'gke-pr.yml job build must run on {HOSTED_X86}', findings)

    def test_authz_and_every_dependency_are_required_from_mutated_files(self):
        original = self.ci_sources()
        self.assertEqual(ci_workflow_findings(*original, others=self.other_sources()), [])
        for index in (0, 1, 6):
            name = Path(CI_SOURCES[index]).name
            authz = '  authz:' + _jobs(original[index])['authz']
            findings = self.mutated_file_findings(index, None, authz, '')
            self.assertIn(f'{name} must start with the verbatim canon authz job', findings)
            # A no-op refusal changes the real canon script and must be caught.
            findings = self.mutated_file_findings(index, 'authz',
                'exit 1; }', ':; }')
            self.assertIn(f'{name} must start with the verbatim canon authz job', findings)
            findings = self.mutated_file_findings(index, 'authz',
                '    permissions: {}\n', '    permissions: {}\n    timeout-minutes: 360\n')
            self.assertIn(f'{name} job authz must declare no timeout-minutes (owner #827)', findings)
            for job, body in _jobs(original[index]).items():
                if job == 'authz':
                    continue
                needs = ci_preflight._job_values(body, 'needs')[0]
                without = [dependency for dependency in ci_preflight._needs(body) if dependency != 'authz']
                for after in ('', '    needs: [' + ', '.join(without) + ']\n'):
                    with self.subTest(workflow=name, job=job, needs=after):
                        findings = self.mutated_file_findings(index, job,
                                                              '    needs: ' + needs + '\n', after)
                        self.assertIn(f'{name} job {job} must need authz', findings)
        for after in ('  pull_request:\n    branches: [main]\n',
                      '  pull_request:\n    paths: [src/**]\n'):
            findings = self.mutated_file_findings(0, None, '  pull_request:\n', after)
            self.assertIn('ci.yml must run on every pull_request without event filters', findings)

    def test_gated_workflows_accept_current_text(self):
        sources = self.ci_sources()
        for index in (4, 5, 7):
            name = Path(CI_SOURCES[index]).name
            with self.subTest(workflow=name):
                self.assertEqual(gated_workflow_findings(sources[index], name), [])
        self.assertEqual(ci_workflow_findings(*sources, others=self.other_sources()), [])

    def test_gated_workflows_refuse_a_removed_authz_job(self):
        sources = self.ci_sources()
        for index in (4, 5, 7):
            name = Path(CI_SOURCES[index]).name
            authz = '  authz:' + _jobs(sources[index])['authz']
            with self.subTest(workflow=name):
                self.assert_gated_mutation(index, None, authz, '',
                    f'{name} must start with the verbatim canon authz job')

    def test_gated_workflows_require_authz_for_every_dependent_job(self):
        for index, job in ((4, 'corpus-parity'), (4, 'corpus-parity-subset'), (5, 'build'),
                           (7, 'build')):
            name = Path(CI_SOURCES[index]).name
            for after in ('', '    needs: [wrong-authz]\n'):
                with self.subTest(workflow=name, job=job, dependency=after):
                    self.assert_gated_mutation(index, job, '    needs: [authz]\n', after,
                        f'{name} job {job} must need authz')

    def test_gated_workflows_refuse_a_one_character_authz_script_change(self):
        for index in (4, 5, 7):
            name = Path(CI_SOURCES[index]).name
            with self.subTest(workflow=name):
                self.assert_gated_mutation(index, 'authz',
                    '          set -eu\n', '          set -ev\n',
                    f'{name} must start with the verbatim canon authz job')

    def test_gated_corpus_refuses_hosted_fallback_expressions(self):
        fallback = "${{ fromJSON('" + POST_RUNNER + "') || 'ubuntu-24.04' }}"
        for job in ('corpus-parity', 'corpus-parity-subset'):
            with self.subTest(job=job):
                expected = EXPECTED_GKE_JOBS['corpus-parity.yml'][job]
                self.assert_gated_mutation(4, job, runner_declaration(expected),
                    f'    runs-on: {fallback}\n',
                    f'corpus-parity.yml job {job} must run on {expected}')

    def test_gated_docs_requires_the_pinned_hosted_build_runner(self):
        self.assertEqual(ci_preflight._job_values(_jobs(self.ci_sources()[5])['build'],
                                                 'runs-on'), ['ubuntu-24.04'])
        self.assert_gated_mutation(5, 'build',
            '    runs-on: ubuntu-24.04\n',
            '    runs-on: ubuntu-latest\n',
            'docs.yml job build must run on ubuntu-24.04')

    def test_gated_workflows_refuse_pull_request_target_and_unreadable_events(self):
        for index in (4, 5, 7):
            name = Path(CI_SOURCES[index]).name
            for after in ('\non:\n  pull_request_target:\n', '\non: *unreadable\n'):
                with self.subTest(workflow=name, events=after):
                    self.assert_gated_mutation(index, None, '\non:\n', after,
                        f'{name} must use readable events without pull_request_target')

    def test_gated_workflows_require_authz_first(self):
        sources = self.ci_sources()
        for index in (4, 5, 7):
            name = Path(CI_SOURCES[index]).name
            original = sources[index]
            authz = '  authz:' + _jobs(original)['authz']
            reordered = in_job(original, None, authz, '').rstrip('\n') + '\n' + authz
            unreadable = in_job(original, None, '\njobs:\n',
                '\njobs:\n  "pre-build":\n    runs-on: ["self-hosted", "pf-gcp-pr"]\n'
                '    steps:\n      - run: "true"\n')
            for after in (reordered, unreadable):
                with self.subTest(workflow=name, job_order=after):
                    self.assert_gated_mutation(index, None, original, after,
                        f'{name} must start with the verbatim canon authz job')

    def test_gated_workflows_refuse_authz_job_overrides_and_extra_steps(self):
        for index in (4, 5, 7):
            name = Path(CI_SOURCES[index]).name
            mutations = [
                ('    name: authz\n', '    name: renamed\n'),
                ('    permissions: {}\n', '    permissions: read-all\n'),
                ('    steps:\n', '    steps:\n      - run: "true"\n'),
            ]
            mutations += [('    steps:\n', override + '    steps:\n') for override in (
                '    needs: [build]\n',
                '    if: always()\n',
                '    env: {}\n',
                '    uses: ./.github/workflows/ci.yml\n',
                '    strategy: {}\n',
                '    continue-on-error: true\n',
            )]
            for before, after in mutations:
                with self.subTest(workflow=name, override=after):
                    self.assert_gated_mutation(index, 'authz', before, after,
                        f'{name} must start with the verbatim canon authz job')

    def test_aggregates_refuse_first_even_when_authz_is_skipped_from_mutated_files(self):
        self.assertEqual(ci_workflow_findings(*self.ci_sources(), others=self.other_sources()), [])
        for index, job in ((1, 'native-live-gate'), (6, 'build-gate')):
            name = Path(CI_SOURCES[index]).name
            for after in ('', AUTHZ_REFUSE_STEP.replace('exit 1', 'true'),
                          AUTHZ_REFUSE_STEP.replace("!= 'success'", "== 'failure'"),
                          AUTHZ_REFUSE_STEP + '      - uses: actions/checkout@11d5960a326750d5838078e36cf38b85af677262 # v4.4.0\n'):
                with self.subTest(workflow=name, mutation=after):
                    findings = self.mutated_file_findings(index, job, AUTHZ_REFUSE_STEP, after)
                    self.assertIn(f'{name} {job} must always run and refuse authz first', findings)
            # Keeping the refusal after checkout cannot satisfy refuse-first.
            findings = self.mutated_file_findings(index, job, AUTHZ_REFUSE_STEP,
                                                  '      - uses: actions/checkout@11d5960a326750d5838078e36cf38b85af677262 # v4.4.0\n' + AUTHZ_REFUSE_STEP)
            self.assertIn(f'{name} {job} must always run and refuse authz first', findings)
            for condition in ('${{ !cancelled() }}', '${{ success() }}'):
                findings = self.mutated_file_findings(index, job, '    if: always()\n',
                                                      '    if: ' + condition + '\n')
                self.assertIn(f'{name} {job} must always run and refuse authz first', findings)
        for before, after in (
                ('    if: always()\n', '    if: success()\n'),
                ('test "$ADMIT_RESULT" = success', 'true'),
                ('test "$ALLOWED" = true', 'true')):
            self.assertIn('gke-pr.yml result must require admission, preflight, native x86 and consistent proof results',
                          self.gke_mutated_findings('result', before, after))

    def test_status_function_jobs_refuse_before_checkout_from_mutated_files(self):
        self.assertEqual(ci_workflow_findings(*self.ci_sources(), others=self.other_sources()), [])
        # ci-post's proof jobs whose condition carries a status function: preflight, and
        # the three smoke legs in place of build, build-arm and kernel-only
        # (corpus-parity-subset is a reusable call and declares no steps).
        for index, job in ((6, 'preflight'), (6, 'smoke'), (6, 'smoke-arm'),
                           (6, 'sanitizers')):
            for after in ('', AUTHZ_REFUSE_STEP.replace('exit 1', 'true'),
                          '      - uses: actions/checkout@11d5960a326750d5838078e36cf38b85af677262 # v4.4.0\n' + AUTHZ_REFUSE_STEP):
                with self.subTest(job=job, mutation=after):
                    findings = self.mutated_file_findings(index, job, AUTHZ_REFUSE_STEP, after)
                    self.assertIn(f'{Path(CI_SOURCES[index]).name} job {job} with a status function must refuse authz first',
                                  findings)

    def test_all_status_functions_require_refusal_and_repository_guards_from_mutated_files(self):
        original = self.ci_sources()
        self.assertEqual(ci_workflow_findings(*original, others=self.other_sources()), [])
        body = _jobs(original[6])['preflight']
        steps = ci_preflight._steps(body)
        checkout = ci_preflight._step_named(steps, '      - uses: actions/checkout@11d5960a326750d5838078e36cf38b85af677262 # v4.4.0')
        verify = ci_preflight._step_named(steps, '      - name: Verify workflow wiring and source guards')
        guard = f'        if: {ci_preflight.AUTHZ_SUCCESS}\n'
        unnamed_run = '      - run: python3 scripts/ci_preflight.py --output-dir build-ci-preflight\n'
        for function in ('always()', 'cancelled()', 'failure()', 'success()'):
            condition = '${{ ' + function + " && needs.authz.result == 'success' }}"
            conditioned = in_job(body, None, f'    if: {AUTHZ_ALWAYS}\n',
                                 f'    if: {condition}\n')
            mutations = (
                (in_job(conditioned, None, AUTHZ_REFUSE_STEP, ''),
                 'ci-post.yml job preflight with a status function must refuse authz first'),
                (in_job(conditioned, None, checkout, in_job(checkout, None, guard, '')),
                 'ci-post.yml job preflight must guard repository steps on authz success'),
                (in_job(conditioned, None, verify, in_job(verify, None, guard, '')),
                 'ci-post.yml job preflight must guard repository steps on authz success'),
                (conditioned + '\n' + unnamed_run,
                 'ci-post.yml job preflight must guard repository steps on authz success'),
            )
            for after, finding in mutations:
                with self.subTest(function=function, mutation=after):
                    findings = self.mutated_file_findings(6, 'preflight', body, after)
                    self.assertIn(finding, findings)
        # An unnamed repository run is allowed with either canon positive guard.
        for condition in (ci_preflight.AUTHZ_SUCCESS, AUTHZ_ALWAYS):
            with self.subTest(positive_condition=condition):
                after = verify + '\n' + unnamed_run + f'        if: {condition}\n'
                changed = in_job(original[6], 'preflight', verify, after)
                self.assertNotEqual(changed, original[6])
                self.assertEqual(ci_preflight.authz_workflow_findings(changed, 'ci-post.yml', 'build-gate'), [])
                findings = self.mutated_file_findings(6, 'preflight', verify,
                                                       after)
                self.assertEqual(findings, [
                    'preflight must keep only checkout, linters, fast checks and diagnostics'])

    def test_ci_contract_pins_parallel_pr_light_and_full_events(self):
        original = self.ci_sources()
        self.assertEqual(ci_workflow_findings(*original), [])
        mutations = (
            (6, '  workflow_dispatch:\n', ''),
            (6, '  smoke-arm:\n', '  missing-smoke-arm:\n'),
            (6, '  sanitizers:\n', '  missing-sanitizers:\n'),
            (6, '  smoke:\n', '  missing-smoke:\n'),
            (6, '  build-x86-gcc133:\n', '  missing-x86-gcc133:\n'),
            (6, '  corpus-parity-subset:\n', '  missing-subset:\n'),
            (6, '  build-gate:\n', '  missing-gate:\n'),
            (6, 'passed "$SANITIZER_RESULT"', 'true'),
            (6, '[[ "$PREFLIGHT_RESULT" == "success" ]]', 'true'),
            (6, 'needs: [authz, changes, preflight,', 'needs: [authz, preflight,'),
            (6, '          CHANGES_RESULT: ${{ needs.changes.result }}\n', ''),
            (6, '          DOCS_ONLY: ${{ needs.changes.outputs.docs_only }}\n',
                "          DOCS_ONLY: 'true'\n"),
            # The docs-only answer is the classifier's, never a constant.
            (6, '      docs_only: ${{ steps.classify.outputs.docs_only }}\n',
                "      docs_only: 'true'\n"),
            # The base's copy judges; the answer is the script's alone.
            (6, 'python3 "$RUNNER_TEMP/ci_docs_only.py" --root . --github-output "$GITHUB_OUTPUT"',
                'python3 scripts/ci_docs_only.py --github-output "$GITHUB_OUTPUT"'),
            (6, 'git show HEAD^1:scripts/ci_docs_only.py', 'git show HEAD:scripts/ci_docs_only.py'),
            (6, '--root . --github-output "$GITHUB_OUTPUT"\n',
                '--root . --github-output "$GITHUB_OUTPUT" || echo docs_only=true >> "$GITHUB_OUTPUT"\n'),
            (6, 'echo "docs_only=false" >> "$GITHUB_OUTPUT"', 'echo "docs_only=true" >> "$GITHUB_OUTPUT"'),
            (6, '          PUSH_FORCED: ${{ github.event.forced }}\n', ''),
            (6, '        id: classify\n', '        id: classify\n        continue-on-error: true\n'),
            (6, '  changes:\n', '  classify:\n'),
            (6, '  sanitizers:\n', '  sanitizers:\n    needs: preflight\n'),
            # The amd64 smoke's CTest line (the first in ci-post.yml) takes no
            # slow-row exclusion, conditional or not.
            (6, ' --output-junit build/ctest-junit.xml\n',
                " --output-junit build/ctest-junit.xml ${{ github.event_name == 'pull_request' "
                "&& matrix.build_type == 'Debug' && '--exclude-label slow' || '' }}\n"),
            (6, ' --output-junit build/ctest-junit.xml\n',
                ' --output-junit build/ctest-junit.xml --exclude-label slow\n'),
            (1, '        default: false', '        default: true'),
            (1, NATIVE_EXCLUSION, ''),
            # Baseline promotion starts from main's push and runs no PR code;
            # it needs the newest verify and parity statuses on the resolved PR head.
            (2, '  push:\n    branches: [main]\n', '  pull_request:\n'),
            (2, '  statuses: read', '  checks: read'),
            (2, '  id-token: write', '  id-token: none'),
            (2, '        with:\n          fetch-depth: 0',
                '        with:\n          ref: ${{ needs.promote-guard.outputs.head_sha }}\n'
                '          fetch-depth: 0'),
            (2, '/commits/$HEAD_SHA/statuses?per_page=100', '/commits/$HEAD_SHA/check-runs'),
            (2, '.["pineforge/parity"] == "success"', 'true'),
            (2, 'if has($s.context) then . else .[$s.context] = $s.state end',
                '.[$s.context] = $s.state'),
            (2, 'echo "green=false" >> "$GITHUB_OUTPUT"; exit 0', 'echo "green=false" >> "$GITHUB_OUTPUT"'),
            # Squash merges: the merge commit is merge_commit_sha, admitted by
            # tree equality with the verified PR head, never by its ancestry,
            # and the campaign tool gets that tree.
            (2, 'MERGE_SHA: ${{ needs.promote-guard.outputs.merge_sha }}',
                'MERGE_SHA: ${{ needs.promote-guard.outputs.head_sha }}'),
            (2, 'HEAD_SHA: ${{ needs.promote-guard.outputs.head_sha }}',
                'HEAD_SHA: ${{ needs.promote-guard.outputs.merge_sha }}'),
            (2, '      head_sha:\n', '      pr_commit:\n'),
            (2, 'git merge-base --is-ancestor "$MERGE_SHA"', 'git merge-base --is-ancestor "$HEAD_SHA"'),
            (2, 'if [ "$merge_tree" != "$head_tree" ]; then', 'if false; then'),
            (2, 'head_tree=$(git rev-parse "$HEAD_SHA^{tree}")',
                'head_tree=$(git rev-parse "$MERGE_SHA^{tree}")'),
            (2, 'echo "ok=false" >> "$GITHUB_OUTPUT"; exit 0\n          fi\n          merge_tree=',
                'echo "ok=false" >> "$GITHUB_OUTPUT"\n          fi\n          merge_tree='),
            (2, 'MERGE_TREE: ${{ steps.exacttree.outputs.merge_tree }}',
                'MERGE_TREE: ${{ needs.promote-guard.outputs.head_sha }}'),
            (2, '--merge-commit "$MERGE_SHA"', '--merge-commit "$HEAD_SHA"'),
            (2, ' --merge-tree "$MERGE_TREE"', ''),
            (2, '--ci-head "$HEAD_SHA"', '--ci-head "$MERGE_SHA"'),
            (2, 'if [ "$code" = "2" ]; then', 'if false; then'),
            (3, '    test_ci_verify_fetch_lock\n    test_ci_verify_slice_1\n',
                '    test_ci_verify_fetch_lock\n'),
            (3, 'APPEND PROPERTY LABELS slow', 'APPEND PROPERTY LABELS other'),
        )
        for index, before, after in mutations:
            with self.subTest(index=index, before=before):
                changed = original.copy()
                self.assertIn(before, changed[index])
                changed[index] = changed[index].replace(before, after, 1)
                self.assertNotEqual(changed[index], original[index])
                self.assertNotEqual(ci_workflow_findings(*changed), [])

    def literal_slow_sources(self, names=EXPECTED_PR_SLOW_ROWS):
        sources = self.ci_sources()
        prefix, body = sources[3].split('set(PINEFORGE_PR_SLOW_TESTS\n', 1)
        _, suffix = body.split('\n)\n', 1)
        sources[3] = (prefix + 'set(PINEFORGE_PR_SLOW_TESTS\n'
                      + '\n'.join('    ' + name for name in names) + '\n)\n' + suffix)
        return sources

    def assert_slow_population_refused(self, names):
        # Judge the valid and changed inputs together so rejecting every list
        # cannot satisfy a negative control. Neither checker result is stubbed.
        actual = [
            ci_workflow_findings(*self.literal_slow_sources()),
            ci_workflow_findings(*self.literal_slow_sources(names)),
        ]
        self.assertEqual(actual, [[], [PR_SLOW_ROWS_FINDING]])

    def test_slow_pins_match_the_registered_rows(self):
        self.assertEqual(ci_preflight.pinned_slow_row_findings(
            ROOT, (ROOT / 'tests/CMakeLists.txt').read_text()), [])

    def test_slow_labels_in_registration_files(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path = 'tests/lanes.d/rows.cmake'
            (root / path).parent.mkdir(parents=True)
            (root / 'runner').mkdir()
            (root / 'runner/CMakeLists.txt').write_text('# No runner tests here.\n')

            def findings(source, *pins):
                (root / path).write_text(source)
                return ci_preflight.pinned_slow_row_findings(
                    root, 'set(rows test_a test_b)\n', frozenset(pins))

            def missing(name, line):
                return (f'slow row not pinned: {name} ({path}:{line}): '
                        'add it to PINNED_SLOW_TEST_ROWS')

            self.assertEqual(findings(
                '# set_tests_properties(ignored PROPERTIES LABELS slow)\n'
                'set_tests_properties(test_a test_b\n'
                '  PROPERTIES TIMEOUT 0 LABELS "slow;mem")\n'),
                [missing('test_a', 2), missing('test_b', 2)])
            self.assertEqual(findings(
                'add_test(NAME test_x_slice_1 COMMAND test_x --slice 1/2)\n'
                'set_tests_properties(test_x_slice_1 PROPERTIES LABELS "mem;slow")\n'),
                [missing('test_x_slice_1', 2)])
            self.assertEqual(findings(
                'set_tests_properties(test_a PROPERTIES LABELS "mem;slower")\n', 'test_a'),
                ["pinned slow row that CMake doesn't label: test_a"])
            self.assertEqual(findings(
                'foreach(row IN LISTS rows)\n'
                '  set_property(TEST ${row} APPEND PROPERTY LABELS slow)\n'
                'endforeach()\n', 'test_b'), [missing('test_a', 2)])
            self.assertEqual(findings(
                'foreach(i RANGE 1 2)\n'
                '  set_tests_properties(test_slice_${i} PROPERTIES LABELS slow)\n'
                'endforeach()\n', 'test_slice_1'), [missing('test_slice_2', 2)])
            self.assertEqual(findings(
                'set(cases quick long)\n'
                'foreach(case IN LISTS cases)\n'
                '  set(labels mem)\n'
                '  if(case MATCHES "^(long|longer)$")\n'
                '    list(APPEND labels slow)\n'
                '  endif()\n'
                '  set_tests_properties(test_${case} PROPERTIES LABELS "${labels}")\n'
                'endforeach()\n'), [missing('test_long', 7)])
            for name in ('${unknown}', 'test_${unknown}'):
                with self.subTest(name=name):
                    result = findings('set_tests_properties(test_a ' + name +
                                      ' PROPERTIES LABELS slow)\n', 'test_a')
                    self.assertEqual(len(result), 1)
                    self.assertIn('NOT COMPARED', result[0])
                    self.assertIn(f'{path}:1', result[0])
                    self.assertIn('unknown', result[0])

    def test_measured_slow_rows_accept_exact_literal_population(self):
        # expectation corrected: 83 -> 105, because Release owns 22 more script rows.
        # expectation corrected: 105 -> 104, because the row that compared two forms of the order core went.
        # expectation corrected: 104 -> 103, because the schema check of the log of admitted orders went with that log.
        # expectation corrected: 103 -> 95, because the eight rows of a reader without a caller went with it.
        self.assertEqual(len(EXPECTED_PR_SLOW_ROWS), 95)
        self.assertEqual(EXPECTED_PR_SLOW_ROWS, tuple(sorted(EXPECTED_PR_SLOW_ROWS)))
        self.assertEqual(ci_preflight.PR_SLOW_ROWS, EXPECTED_PR_SLOW_ROWS)
        actual = [
            ci_workflow_findings(*self.ci_sources()),
            ci_workflow_findings(*self.literal_slow_sources()),
        ]
        self.assertEqual(actual, [[], []])

    def test_measured_slow_rows_refuse_each_missing_slice(self):
        # Only the CMake list varies here. Exercise the real rule without
        # re-reading and checking every workflow for every missing name.
        cmake = self.literal_slow_sources()[3]
        valid = ci_preflight.slow_row_findings(cmake)
        for family, count in (('test_ci_verify', 48), ('test_ci_preflight', 8)):
            for index in range(1, count + 1):
                name = f'{family}_slice_{index}'
                with self.subTest(missing=name):
                    changed = cmake.replace(f'    {name}\n', '', 1)
                    self.assertEqual([valid, ci_preflight.slow_row_findings(changed)],
                                     [[], [PR_SLOW_ROWS_FINDING]])

    def test_measured_slow_rows_refuse_added_name(self):
        # The cover is already registered; adding it changes only the slow set.
        names = tuple(sorted((*EXPECTED_PR_SLOW_ROWS, 'test_open_report_rows_flat_slices_cover')))
        self.assert_slow_population_refused(names)

    def test_measured_slow_rows_refuse_reordering_duplicates_and_substitution(self):
        for family in ('test_ci_verify', 'test_ci_preflight'):
            index = EXPECTED_PR_SLOW_ROWS.index(f'{family}_slice_1')
            reordered = list(EXPECTED_PR_SLOW_ROWS)
            reordered[index:index + 2] = reversed(reordered[index:index + 2])
            duplicated = list(EXPECTED_PR_SLOW_ROWS)
            duplicated[index + 1] = duplicated[index]
            substituted = list(EXPECTED_PR_SLOW_ROWS)
            substituted[index] = family
            for mutation, names in (('reordered', reordered), ('duplicated', duplicated),
                                    ('substituted', substituted)):
                with self.subTest(family=family, mutation=mutation):
                    self.assert_slow_population_refused(names)

    def test_measured_slow_rows_refuse_variable_in_place_of_literal(self):
        sources = self.literal_slow_sources()
        literal = '    test_native_bar_open_hook\n'
        self.assertEqual(sources[3].count(literal), 1)
        changed = sources.copy()
        changed[3] = sources[3].replace(literal, '    ${PINEFORGE_BAR_OPEN_ROW}\n', 1)
        self.assertEqual(
            [ci_workflow_findings(*sources), ci_workflow_findings(*changed)],
            [[], [PR_SLOW_ROWS_FINDING]])

    def test_documented_slow_row_counts_match_literal_population(self):
        text = (ROOT / 'docs/ci.md').read_text()
        # The literal list sorts lexically, but the documented range is numeric.
        slices = sorted((name for name in EXPECTED_PR_SLOW_ROWS
                         if name.startswith('test_ci_verify_slice_')),
                        key=lambda name: int(name.rsplit('_', 1)[1]))
        self.assertTrue(slices, 'verifier slice inventory must not be empty')
        ranges = re.findall(
            r'rows, among them `(test_ci_verify_slice_\d+)` through '
            r'`(test_ci_verify_slice_\d+)`,', text)
        self.assertEqual(ranges, [(slices[0], slices[-1])],
                         'documented slow slice inventory')
        counts = re.findall(
            r'^the (\d+) CTest rows labelled `slow` in `tests/CMakeLists.txt`$'
            r'|^The label `slow` (?:is|includes) `PINEFORGE_PR_SLOW_TESTS` '
            r'in `tests/CMakeLists.txt`: (\d+)$', text, re.MULTILINE)
        self.assertEqual([int(first or second) for first, second in counts],
                         [len(EXPECTED_PR_SLOW_ROWS)] * 2)
        # expectation corrected: 71 -> 90, because docs/ci.md now states the
        # size of the pinned set (89 names, 90 with test_cr559_map_capacity_cli)
        # instead of the retired 43 + 28 = 71 breakdown, which had fallen
        # behind the pin.
        inventory = re.findall(
            r'pins all (\d+) source-labelled names: (\d+) from the\n'
            r'`PINEFORGE_PR_SLOW_TESTS` loop and (\d+) direct CMake', text)
        # expectation corrected: 71 -> 92 and 28 -> 49, because the actual
        # source census exposes a pre-existing 18-name direct inventory gap
        # plus three new population rows; the loop still contains 43 names.
        # expectation corrected: 92 -> 93 and 49 -> 50, because the boundary
        # adds one direct name to the existing group (still 39 sites).
        # The historical 18-name gap and all four new population names are
        # already included in 93; neither is added a second time.
        # expectation corrected: 93 -> 94 and 50 -> 51, because main's CLI
        # row adds one direct name and one assignment site (39 -> 40).
        # expectation corrected: 94 -> 134 and 43 -> 83, because the verifier adds
        # 40 names to the timing list and none to the direct labels.
        # expectation corrected: 134 -> 164, because 22 loop and eight direct rows move to Release.
        # expectation corrected: 164/59 -> 168/63, because four report rows join the direct labels.
        # expectation corrected: 168/63 -> 169/64, because the resident map prefix gains a direct label.
        # expectation corrected: 169/64 -> 168/63, the retained sequence sweep is gone; 168/63 -> 171/66, two long-run memory rows and the map prefix.
        # expectation corrected: 171/66 -> 179/74, two memory cases of the batch outputs and six rows of the tick list.
        # expectation corrected: 179/74 -> 176/71, the three slow rows on the roster's opening index left together with that index.
        # expectation corrected: 176/105 -> 175/104, because the row that compared two forms of the order core went.
        # expectation corrected: 175/71 -> 176/72, the batch of a thousand orders.
        # expectation corrected: 176/72 -> 175/71, because the second row that ran the 100,000 scale-outs went.
        # expectation corrected: 175/71 -> 174/70, because the cache sweep of the second file of closed rows went with it.
        # expectation corrected: 174/104 -> 173/103, because the schema check of the log of admitted orders went with that log.
        # expectation corrected: 173/70 -> 177/74, two runs of the living memory and two batches of many orders.
        # expectation corrected: 177/103 -> 169/95, because the eight rows of a reader without a caller went with it.
        # expectation corrected: 169/74 -> 188/93, twenty live rows of the runner join and a row that is gone leaves.
        # expectation corrected: 188/93 -> 189/94, the row that counts what saving a live run costs joins.
        # expectation corrected: 189/94 -> 192/97, three more rows of the runner count a restart's work.
        self.assertEqual(inventory, [('192', '95', '97')])
        self.assertIn('The timing list contains 95 names, and 97 additional names', text)
        self.assertIn('making 192 distinct pinned slow names.', text)
        self.assertIn('`PINNED_SLOW_TEST_ROWS` includes `test_cr559_map_capacity_cli`', text)

    def test_documented_slow_rows_refuse_same_size_wrong_slice(self):
        text = (ROOT / 'docs/ci.md').read_text()
        before = ('rows, among them `test_ci_verify_slice_1` through '
                  '`test_ci_verify_slice_48`,')
        self.assertEqual(text.count(before), 1)
        changed = text.replace(before, before.replace('_48`', '_47`'), 1)
        self.assertNotEqual(changed, text)
        self.assertEqual(len(changed.splitlines()), len(text.splitlines()))
        with mock.patch.object(Path, 'read_text', return_value=changed) as read_doc:
            with self.assertRaisesRegex(AssertionError, 'documented slow slice inventory'):
                self.test_documented_slow_row_counts_match_literal_population()
        read_doc.assert_called_once_with()

    def test_floor_table_documentation_anchors_point_to_definition(self):
        source = (ROOT / 'scripts/ci_verify.py').read_text().splitlines()
        for path, count in (('CONTRIBUTING.md', 1), ('docs/pages/contributing-llm.md', 2),
                            ('docs/pages/native-engine.md', 1)):
            text = (ROOT / path).read_text()
            anchors = re.findall(r'`PRIVATE_FIXTURE_PROFILE_FLOORS`\s+'
                                 r'ci_verify\.py:(\d+)\s+table', text)
            self.assertEqual(len(anchors), count, path)
            for number in anchors:
                with self.subTest(path=path, line=number):
                    self.assertEqual(source[int(number) - 1],
                                     'PRIVATE_FIXTURE_PROFILE_FLOORS = {')

    def test_baseline_promotion_accepts_qualified_base_ref(self):
        sources = self.ci_sources()
        short = 'git merge-base --is-ancestor "$MERGE_SHA" "origin/$BASE_REF"'
        qualified = ('git merge-base --is-ancestor "$MERGE_SHA" '
                     '"refs/remotes/origin/$BASE_REF"')
        # Supply the same qualified input before and after the workflow fix.
        sources[2] = sources[2].replace(short, qualified)
        self.assertEqual(sources[2].count(qualified), 1)
        self.assertEqual(ci_workflow_findings(*sources, others=self.other_sources()), [])

    def test_baseline_promotion_rejects_short_base_ref(self):
        sources = self.ci_sources()
        short = 'git merge-base --is-ancestor "$MERGE_SHA" "origin/$BASE_REF"'
        qualified = ('git merge-base --is-ancestor "$MERGE_SHA" '
                     '"refs/remotes/origin/$BASE_REF"')
        # Supply the old command even when the workflow already uses the fix.
        sources[2] = sources[2].replace(qualified, short)
        self.assertEqual(sources[2].count(short), 1)
        self.assertIn('baseline promotion must admit a squash merge by tree equality only',
                      ci_workflow_findings(*sources, others=self.other_sources()))

    def test_baseline_promotion_rejects_later_pr_head_checkout(self):
        finding = ("baseline promotion must run main's copy and require "
                   "the latest head verify and parity statuses")
        self.assertNotIn(finding, ci_workflow_findings(*self.ci_sources(),
                                                      others=self.other_sources()))
        anchor = '      - name: Mint an org App token to read the campaign tooling\n'
        checkout = ('      - uses: actions/checkout@3d3c42e5aac5ba805825da76410c181273ba90b1\n'
                    "        if: steps.ci.outputs.green == 'true'\n"
                    '        with:\n'
                    '          ref: ${{ needs.promote-guard.outputs.head_sha }}\n')
        findings = self.mutated_file_findings(2, 'promote', anchor, checkout + anchor)
        self.assertIn(finding, findings)

    def promotion_head_gate_result(self, pages, *, workflow=None,
                                   token='fixture-token', api_exit=0, axis='engine',
                                   check_pages=()):
        """Run the workflow's head gate with real jq and a fake API transport."""
        bash = shutil.which('bash')
        jq = shutil.which('jq')
        if bash is None or jq is None:
            self.fail('NOT COMPARED: promotion head gate tools; expected [bash and jq], '
                      f'actual [bash {"present" if bash else "missing"}, '
                      f'jq {"present" if jq else "missing"}]')
        workflow = self.ci_sources()[2] if workflow is None else workflow
        script = job_script(workflow, 'promote', 'Confirm the gate on the PR head')
        script = script.replace('${{ github.repository }}', 'owner/engine')
        self.assertNotIn('${{', script)
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            gh = root / 'gh'
            gh.write_text('#!' + sys.executable + ' -I\n'
                'import json, os, pathlib, sys\n'
                f'pages = {pages!r}\ncheck_pages = {check_pages!r}\napi_exit = {api_exit!r}\n'
                'args = sys.argv[1:]\n'
                'with pathlib.Path(__file__).with_name("lookup").open("a") as log:\n'
                '    log.write(" ".join(args) + "\\n")\n'
                'endpoints = {"statuses": pages, "check-runs": check_pages}\n'
                'prefix = "repos/owner/engine/commits/" + "a" * 40 + "/"\n'
                'if os.environ.get("GH_TOKEN") != "fixture-token":\n'
                '    raise SystemExit(2)\n'
                'for route, response in endpoints.items():\n'
                '    if args == ["api", "--paginate", prefix + route + "?per_page=100"]:\n'
                '        for page in response: print(json.dumps(page))\n'
                '        raise SystemExit(api_exit)\n'
                'raise SystemExit(2)\n')
            gh.chmod(0o755)
            output = root / 'outputs'
            lookup = root / 'lookup'
            result = subprocess.run(
                [bash, '--noprofile', '--norc', '-eo', 'pipefail', '-c', script],
                env={'PATH': directory + os.pathsep + os.environ.get('PATH', '/usr/bin:/bin'),
                     'GH_TOKEN': token, 'HEAD_SHA': 'a' * 40, 'AXIS': axis,
                     'GITHUB_OUTPUT': str(output)},
                capture_output=True, text=True)
            return (result, output.read_text() if output.exists() else '',
                    lookup.read_text() if lookup.exists() else '')

    def test_baseline_promotion_requires_the_latest_head_gate(self):
        sources = self.ci_sources()
        self.assertEqual(ci_workflow_findings(*sources), [])
        parity = {'context': 'pineforge/parity', 'state': 'success'}
        verify = {'context': 'pineforge/verify', 'state': 'success'}
        cases = (
            ('parity-only', [[parity]], False),
            ('verify-failed', [[{**verify, 'state': 'failure'}, parity]], False),
            ('verify-pending', [[{**verify, 'state': 'pending'}, parity]], False),
            ('both-green', [[verify, parity]], True),
            ('verify-only', [[verify]], False),
            ('no-statuses', [[]], False),
            ('parity-failed', [[verify, {**parity, 'state': 'failure'}]], False),
            ('parity-pending', [[verify, {**parity, 'state': 'pending'}]], False),
            ('parity-on-later-page', [[verify], [parity]], True),
            ('newer-parity-red', [[{**parity, 'state': 'failure'}], [parity, verify]], False),
            ('newer-parity-pending', [[{**parity, 'state': 'pending'}], [parity, verify]], False),
            ('newer-verify-red', [[{**verify, 'state': 'failure'}], [verify, parity]], False),
            ('newer-green', [[parity], [{**parity, 'state': 'failure'}, verify]], True),
        )
        for name, pages, green in cases:
            with self.subTest(statuses=name):
                result, output, lookup = self.promotion_head_gate_result(
                    pages, workflow=sources[2])
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertEqual(output, f'green={str(green).lower()}\n')
                self.assertEqual(lookup, 'api --paginate repos/owner/engine/commits/'
                                 + 'a' * 40 + '/statuses?per_page=100\n')

        gate = {'context': 'gate', 'state': 'success'}
        pending = {**gate, 'state': 'pending'}
        legacy = {'id': 10, 'app': {'id': 1}, 'name': 'gate', 'conclusion': 'success'}
        smoke = {'id': 11, 'app': {'id': 1}, 'name': 'smoke', 'conclusion': 'failure'}
        cases = (
            ('no-gate', [[]], [[]], False),
            ('legacy-only-on-later-page', [[]], [[], [legacy]], True),
            ('legacy-superseded', [[]], [[legacy], [{**legacy, 'id': 12, 'conclusion': None}]], False),
            ('status-only', [[gate]], [[]], True),
            ('newer-pending-status', [[pending], [gate]], [[legacy]], False),
            ('failing-run-on-later-page', [[gate]], [[legacy], [smoke]], False),
            ('older-failure', [[gate]], [[smoke], [{**smoke, 'id': 12, 'conclusion': 'success'}]], True),
        )
        for name, statuses, runs, green in cases:
            with self.subTest(codegen_gate=name):
                # expectation corrected: a check-runs page of its records alone ->
                # each page also carries total_count, the number of records over
                # all pages, because the gate now checks every page and record
                # before it reads any and refuses a page without that count.
                total = sum(len(page) for page in runs)
                result, output, lookup = self.promotion_head_gate_result(
                    statuses, workflow=sources[2], axis='codegen',
                    check_pages=[{'total_count': total, 'check_runs': page} for page in runs])
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertEqual(output, f'green={str(green).lower()}\n')
                prefix = 'api --paginate repos/owner/engine/commits/' + 'a' * 40
                self.assertEqual(lookup, prefix + '/check-runs?per_page=100\n'
                                 + prefix + '/statuses?per_page=100\n')

    def test_baseline_promotion_head_gate_refuses_status_transport_errors(self):
        pages = [[{'context': 'pineforge/parity', 'state': 'success'}]]
        for options, code in (({'api_exit': 1}, 1), ({'token': ''}, 2)):
            with self.subTest(transport=options):
                result, output, lookup = self.promotion_head_gate_result(pages, **options)
                self.assertEqual(result.returncode, code, result.stdout + result.stderr)
                self.assertEqual(output, '')
                self.assertEqual(lookup, 'api --paginate repos/owner/engine/commits/'
                                 + 'a' * 40 + '/statuses?per_page=100\n')

    def test_baseline_promotion_rejects_head_status_policy_mutations(self):
        original = self.ci_sources()
        self.assertEqual(ci_workflow_findings(*original), [])
        parity = '.["pineforge/parity"] == "success"'
        verify = '.["pineforge/verify"] == "success"'
        required = verify + ' and ' + parity
        finding = ("baseline promotion must run main's copy and require "
                   "the latest head verify and parity statuses")
        for predicate in (verify + ' or ' + parity, '(' + required, required + ')',
                          '((' + required + ')', '(' + required + '))',
                          '(' + required + ') or true', '(' + required + ') and true',
                          'not (' + required + ')', '(' + required + ') | true',
                          verify, parity, 'true',
                          required.replace('== "success"', '== "failure"', 1)):
            with self.subTest(predicate=predicate):
                changed = original.copy()
                changed[2] = in_step(changed[2], 'promote', 'Confirm the gate on the PR head',
                                     required, predicate)
                self.assertNotEqual(changed[2], original[2])
                self.assertIn(finding, ci_workflow_findings(*changed))

    def test_baseline_promotion_head_predicate_four_rows_and_wrapping(self):
        original = self.ci_sources()
        self.assertEqual(ci_workflow_findings(*original), [])
        parity = '.["pineforge/parity"] == "success"'
        verify = '.["pineforge/verify"] == "success"'
        required = verify + ' and ' + parity
        finding = ("baseline promotion must run main's copy and require "
                   "the latest head verify and parity statuses")
        cases = (
            ('parenthesized-verify-and-parity', '(' + required + ')', []),
            ('neither-required', 'true', [finding]),
            ('parenthesized-parity-only', '(' + parity + ')', [finding]),
            ('verify-only', verify, [finding]),
        )
        for name, predicate, expected in cases:
            with self.subTest(policy=name):
                changed = original.copy()
                changed[2] = in_step(changed[2], 'promote', 'Confirm the gate on the PR head',
                                     required, predicate)
                self.assertNotEqual(changed[2], original[2])
                self.assertEqual(ci_workflow_findings(*changed), expected)
        for predicate in ('  ' + required + '  ', '( ( ' + required + ' ) )',
                          '(\n              ( ' + required + ' )\n              )'):
            with self.subTest(wrapping=predicate):
                changed = original.copy()
                changed[2] = in_step(changed[2], 'promote', 'Confirm the gate on the PR head',
                                     required, predicate)
                self.assertNotEqual(changed[2], original[2])
                self.assertEqual(ci_workflow_findings(*changed), [])

    def test_promotion_guard_permissions_are_exactly_the_two_reads(self):
        # expectation corrected: a guard granting `contents: read` next to
        # `pull-requests: read` refused -> required, because the guard now reads
        # the pushed commit's parent and file list, which a private repository
        # serves only with that grant.
        finding = 'baseline promotion must start with the pinned read-only promote-guard'
        granted = '    permissions:\n      contents: read\n      pull-requests: read\n'
        comment = '    # a private repo needs both grants for them. No secrets or OIDC here.\n'
        original = self.ci_sources()
        self.assertEqual(
            ci_preflight._job_values(_jobs(original[2])['promote-guard'], 'permissions'),
            ['contents: read pull-requests: read'])
        self.assertEqual(ci_preflight.PROMOTE_GUARD.count(granted), 1)
        self.assertEqual(ci_preflight.PROMOTE_GUARD.count(comment), 1)

        def findings_with_the_same_edit_in_the_pin(before, after):
            """Only the permissions control can refuse an edit the pin carries too."""
            changed = original.copy()
            changed[2] = in_job(changed[2], 'promote-guard', before, after)
            self.assertNotEqual(changed[2], original[2])
            pinned = ci_preflight.PROMOTE_GUARD.replace(before, after)
            self.assertEqual('  promote-guard:' + _jobs(changed[2])['promote-guard'], pinned)
            with mock.patch.object(ci_preflight, 'PROMOTE_GUARD', pinned):
                return ci_workflow_findings(*changed)

        # The pin follows an edit made to both copies: a changed comment passes.
        self.assertNotIn(finding, findings_with_the_same_edit_in_the_pin(
            comment, '    # a private repo needs both grants for them.\n'))
        for name, block in (
                ('contents write', '    permissions:\n      contents: write\n      pull-requests: read\n'),
                ('pull-requests write', '    permissions:\n      contents: read\n      pull-requests: write\n'),
                ('one more write scope', granted + '      statuses: write\n'),
                ('one more read scope', granted + '      statuses: read\n'),
                ('pull-requests read alone', '    permissions:\n      pull-requests: read\n'),
                ('contents read alone', '    permissions:\n      contents: read\n'),
                ('the other order', '    permissions:\n      pull-requests: read\n      contents: read\n')):
            with self.subTest(permissions=name):
                self.assertIn(finding, findings_with_the_same_edit_in_the_pin(granted, block))
                self.assertIn(finding, self.mutated_file_findings(2, 'promote-guard', granted, block))

    def test_promotion_guard_rejects_missing_pull_requests_read_permission(self):
        finding = 'baseline promotion must start with the pinned read-only promote-guard'
        findings = self.mutated_file_findings(
            2, 'promote-guard', '      pull-requests: read\n', '')
        self.assertIn(finding, findings)

    def test_promotion_guard_rejects_mutations_of_the_real_workflow(self):
        original = self.ci_sources()
        self.assertEqual(ci_workflow_findings(*original), [])
        jobs = _jobs(original[2])
        # expectation corrected: ['pull-requests: read'] ->
        # ['contents: read pull-requests: read'], because the guard also reads
        # the pushed commit's parent and file list.
        self.assertEqual(ci_preflight._job_values(jobs['promote-guard'], 'permissions'),
                         ['contents: read pull-requests: read'])
        for forbidden in ('secrets.', 'checkout', 'id-token'):
            self.assertNotIn(forbidden, jobs['promote-guard'])
        self.assertEqual(ci_preflight._job_values(jobs['promote'], 'needs'), ['[promote-guard]'])
        guard_finding = 'baseline promotion must start with the pinned read-only promote-guard'
        needs_finding = ('baseline promotion must need promote-guard and require '
                         'successful authorization')
        run_block = '        run: |\n' + ''.join(
            '          ' + line + '\n'
            for line in job_script(original[2], 'promote-guard',
                                    PROMOTION_AUTHORIZATION_STEP).splitlines())
        fail = ('          fail() { echo "::error title=authz::$1"; '
                'echo "authz: REFUSED: $1" >> "$GITHUB_STEP_SUMMARY"; exit 1; }\n')
        lookup = ('                  perm=$(gh api "repos/$REPO/collaborators/$MERGED_BY/permission" '
                  '--jq .permission 2>/dev/null || echo none)\n')
        author_lookup = ('                      perm=$(gh api "repos/$REPO/collaborators/$PR_AUTHOR/permission" '
                         '--jq .permission 2>/dev/null || echo none)\n')
        default = ('            *) fail "event $EVENT does not run baseline promotion '
                   '(only push and workflow_dispatch are allowed)" ;;\n')
        permissions = '    permissions:\n      contents: read\n      pull-requests: read\n'
        mutations = [
            ('promote-guard', run_block, '        run: |\n          exit 0\n', guard_finding),
            ('promote-guard', fail, '          fail() { :; }\n', guard_finding),
            ('promote-guard',
             '              [ "$HEAD_REPO" = "$REPO" ] || fail "pull request from another repository (${HEAD_REPO:-unknown})"\n',
             '', guard_finding),
            ('promote-guard',
             '              [ "$HEAD_IS_FORK" = "false" ] || fail "pull request from a fork"\n',
             '', guard_finding),
            ('promote-guard', '                OWNER|MEMBER|COLLABORATOR) ;;\n',
             '                *) ;;\n', guard_finding),
            ('promote-guard', '"dependabot[bot] pineforge-app[bot]"',
             '"dependabot[bot] pineforge-app[bot] another[bot]"', guard_finding),
            ('promote-guard', author_lookup, '', guard_finding),
            ('promote-guard', author_lookup,
             author_lookup.replace('|| echo none)', '|| echo write)'), guard_finding),
            ('promote-guard', lookup, '', guard_finding),
            ('promote-guard',
             '              [ -n "$MERGED_BY" ] || fail "push merger is empty"\n',
             '', guard_finding),
            ('promote-guard', lookup,
             lookup.replace('|| echo none)', '|| echo write)'), guard_finding),
            ('promote-guard', 'admin|maintain|write)', 'admin|maintain|write|read)', guard_finding),
            ('promote-guard',
             'case "$perm" in admin|maintain|write) ;; *) fail "push merger ',
             'case "$perm" in admin|maintain|write|read) ;; *) fail "push merger ',
             guard_finding),
            ('promote-guard', default, '', guard_finding),
            ('promote-guard', '            workflow_dispatch)\n',
             '            push|workflow_dispatch)\n', guard_finding),
            ('promote-guard', '            push)\n',
             '            push)\n              exit 0\n', guard_finding),
            ('promote-guard', permissions, '', guard_finding),
            ('promote-guard', permissions,
             '    permissions: {id-token: write}\n', guard_finding),
            ('promote-guard', permissions, '    permissions: {}\n', guard_finding),
            ('promote-guard', '    steps:\n',
             '    env:\n      KEY: ${{ secrets.PINEFORGE_APP_PRIVATE_KEY }}\n'
             '    steps:\n', guard_finding),
            ('promote-guard', '    steps:\n',
             '    steps:\n      - uses: actions/checkout@11d5960a326750d5838078e36cf38b85af677262 # v4.4.0\n', guard_finding),
            ('promote-guard', '    steps:\n',
             '    if: false\n    steps:\n', guard_finding),
            ('promote-guard', '    steps:\n',
             '    continue-on-error: true\n    steps:\n', guard_finding),
            ('promote-guard', '        run: |\n',
             '        continue-on-error: true\n        run: |\n', guard_finding),
            # The pinned guard block now carries the hosted image; the retired GKE
            # label and any other image change the verbatim block.
            ('promote-guard', '    runs-on: ubuntu-24.04\n',
             f'    runs-on: {GKE_2}\n', guard_finding),
            ('promote-guard', '    runs-on: ubuntu-24.04\n',
             '    runs-on: ubuntu-latest\n', guard_finding),
            ('promote-guard',
             '          # and the org\'s own GitHub App bot logins by name (space-separated), nothing else.\n',
             '', guard_finding),
            ('promote-guard',
             '      - name: Only our own merged pull requests and dispatches promote the baseline\n',
             '      - name: Changed promotion guard step\n', guard_finding),
            ('promote-guard', '\n\n', '\n', guard_finding),
            ('promote-guard', '      ok: ${{ steps.authorize.outputs.ok }}\n',
             '      ok: ${{ steps.pr.outputs.ok }}\n', guard_finding),
            ('promote-guard', '        id: authorize\n',
             '        id: authorize\n        continue-on-error: true\n', guard_finding),
            ('promote-guard', "        if: steps.pr.outputs.ok == 'true'\n",
             '', guard_finding),
            ('promote', '    needs: [promote-guard]\n', '', needs_finding),
            ('promote', '    needs: [promote-guard]\n',
             '    needs: []\n', needs_finding),
            ('promote', '    needs: [promote-guard]\n',
             '    needs: [promote-guard, another-job]\n', needs_finding),
            ('promote',
             f'    if: {ci_preflight.PROMOTE_IF}\n',
             '    if: ${{ always() }}\n', needs_finding),
            ('promote', f'    if: {ci_preflight.PROMOTE_IF}\n', '', needs_finding),
            ('promote', f'    if: {ci_preflight.PROMOTE_IF}\n',
             "    if: ${{ needs.promote-guard.outputs.ok == 'true' }}\n", needs_finding),
            ('promote', f'    if: {ci_preflight.PROMOTE_IF}\n',
             "    if: ${{ needs.promote-guard.result == 'success' }}\n", needs_finding),
        ]
        # Each resolved API binding is independently required, not merely a word
        # elsewhere in the file. In particular HEAD_IS_FORK must not disappear.
        for key, value in (
                ('EVENT', '${{ github.event_name }}'),
                ('REPO', '${{ github.repository }}'),
                ('HEAD_REPO', '${{ steps.pr.outputs.head_repo }}'),
                ('HEAD_IS_FORK', '${{ steps.pr.outputs.head_is_fork }}'),
                ('ASSOCIATION', '${{ steps.pr.outputs.association }}'),
                ('PR_AUTHOR', '${{ steps.pr.outputs.pr_author }}'),
                ('MERGED_BY', '${{ steps.pr.outputs.merged_by }}'),
                ('GH_TOKEN', '${{ github.token }}   # read-only use: permission lookups for the PR author and merger'),
                ('ALLOWED_BOTS', '"dependabot[bot] pineforge-app[bot]"')):
            mutations.append(('promote-guard', f'          {key}: {value}\n', '', guard_finding))
        for job, before, after, finding in mutations:
            with self.subTest(job=job, before=before, after=after):
                changed = original.copy()
                changed[2] = in_job(changed[2], job, before, after)
                self.assertNotEqual(changed[2], original[2])
                self.assertIn(finding, ci_workflow_findings(*changed))
        for before, after in (
                ('              [ -n "$ASSOCIATION" ] || fail "pull request author association is empty"\n', ''),
                ('              [ -n "$PR_AUTHOR" ] || fail "pull request author is empty"\n', ''),
                ('              [ -n "$REPO" ] || fail "repository is empty"\n', ''),
                ('          HEAD_IS_FORK: ${{ steps.pr.outputs.head_is_fork }}\n',
                 '          HEAD_IS_FORK: ${{ github.event.pull_request.head.repo.fork }}\n'),
                ('            push)\n', '            pull_request_target)\n')):
            with self.subTest(authorization=before):
                changed = original.copy()
                changed[2] = in_step(changed[2], 'promote-guard',
                                     PROMOTION_AUTHORIZATION_STEP, before, after)
                self.assertIn(guard_finding, ci_workflow_findings(*changed))
        for before, after in (
                ('jobs:\n  promote-guard:\n', 'jobs:\n  unexpected:\n    runs-on: ubuntu-latest\n  promote-guard:\n'),
                ('  promote-guard:\n', '  promote-guard: # changed header\n'),
                ('  promote-guard:\n', '  renamed-guard:\n'),
                ('  promote:\n', '  promote-guard:\n'),
                ('          echo "ok=true" >> "$GITHUB_OUTPUT"\n\n  promote:\n',
                 '          echo "ok=true" >> "$GITHUB_OUTPUT"\n  promote:\n')):
            with self.subTest(header=after):
                changed = original.copy()
                self.assertIn(before, changed[2])
                changed[2] = changed[2].replace(before, after, 1)
                self.assertIn(guard_finding, ci_workflow_findings(*changed))
        # Keeping both bodies but moving the guard after promote still
        # violates the first-job contract.
        guard_at = original[2].index('\n  promote-guard:')
        promote_at = original[2].index('\n  promote:')
        changed = original.copy()
        changed[2] = original[2][:guard_at] + original[2][promote_at:]
        self.assertIn(guard_finding, ci_workflow_findings(*changed))
        changed = original.copy()
        changed[2] = (original[2][:guard_at] + original[2][promote_at:]
                      + original[2][guard_at:promote_at])
        self.assertIn(guard_finding, ci_workflow_findings(*changed))
        for before, after in (
                ('  workflow_dispatch:\n', '  push:\n'),
                ('  push:\n    branches: [main]\n',
                 '  pull_request_target:\n    types: [closed]\n')):
            with self.subTest(trigger=after):
                changed = original.copy()
                self.assertIn(before, changed[2])
                changed[2] = changed[2].replace(before, after, 1)
                self.assertIn("baseline promotion must run main's copy and require "
                              "the latest head verify and parity statuses",
                              ci_workflow_findings(*changed))

    @staticmethod
    def quoted_key_lint_findings(workflow, setting):
        """The action-pin lint's refusal of an injected setting whose key is quoted.

        The promotion guard reads a quoted key like the plain one, so its own
        findings do not change; the YAML whitelist refuses the quoted key too,
        first, at the line the setting starts on in the changed workflow.
        """
        if not setting.lstrip(' ').startswith(('"', "'")):
            return []
        number = workflow.count('\n', 0, workflow.index(setting)) + 1
        return [ActionPins.unsupported_finding(
            CI_SOURCES[2], number, setting.strip(), 'quoted keys')]

    def test_promotion_guard_rejects_workflow_defaults_and_env(self):
        original = self.ci_sources()
        self.assertEqual(ci_workflow_findings(*original), [])
        self.assertEqual(original[2].count('\njobs:\n'), 1)
        settings = (
            ('defaults', 'defaults:\n  run:\n    shell: bash -c "exit 0" -- {0}\n'),
            ('env', 'env:\n  KEY: ${{ secrets.PINEFORGE_APP_PRIVATE_KEY }}\n'),
            ('defaults', 'defaults: {}\n'),
            ('env', 'env: {}\n'),
            ('defaults', "'defaults': {run: {shell: bash}}\n"),
            ('env', '"env": {PUBLIC_VALUE: harmless}\n'),
        )
        for key, setting in settings:
            with self.subTest(setting=setting):
                changed = original.copy()
                changed[2] = changed[2].replace('\njobs:\n', '\n' + setting + 'jobs:\n', 1)
                self.assertNotEqual(changed[2], original[2])
                self.assertEqual(_jobs(changed[2]), _jobs(original[2]))
                # promote-guard runs on a GKE pod: a workflow-level secret reaches it too.
                # promote-guard is a pinned hosted verification job: a workflow-level
                # secret reaches it too, and the exact-pin rule refuses that once.
                credentials = [] if 'secrets.' not in setting else [
                    'promote-baseline.yml job promote-guard must not expose credentials '
                    'on a pinned verification job',
                ]
                # ci_workflow_findings reports runner findings first, then the
                # action-pin lint, then the App-token environment finding, then
                # the promotion findings.
                app_token = []
                if key == 'env' and 'secrets.PINEFORGE_APP_PRIVATE_KEY' in setting:
                    # The inherited key also reaches the unbound guard job;
                    # retain the original workflow-level refusal below it.
                    app_token = [AppTokenEnvironments.finding(
                        'promote-baseline.yml', 'promote-guard')]
                expected = (credentials + self.quoted_key_lint_findings(changed[2], setting)
                            + app_token + [
                                f'baseline promotion must not define workflow-level {key}',
                            ])
                self.assertEqual(ci_workflow_findings(*changed), expected)

    def test_promotion_guard_rejects_job_defaults(self):
        original = self.ci_sources()
        self.assertEqual(ci_workflow_findings(*original), [])
        for setting in (
                '    defaults:\n      run:\n        shell: bash -c "exit 0" -- {0}\n',
                '    defaults: {}\n',
                '    "defaults": {run: {shell: bash}}\n'):
            with self.subTest(setting=setting):
                changed = original.copy()
                changed[2] = in_job(changed[2], 'promote-guard', '    steps:\n',
                                    setting + '    steps:\n')
                self.assertNotEqual(changed[2], original[2])
                expected = self.quoted_key_lint_findings(changed[2], setting) + [
                    'baseline promotion promote-guard must not define job-level defaults',
                    'baseline promotion must start with the pinned read-only promote-guard',
                ]
                self.assertEqual(ci_workflow_findings(*changed), expected)

    def promotion_guard_result(self, *, workflow=None, **overrides):
        """Run the real workflow shell; only the external gh CLI is stubbed."""
        bash = shutil.which('bash')
        if bash is None:
            self.fail('NOT RUN: bash is required to execute the promote-guard decision cases')
        if workflow is None:
            workflow = self.ci_sources()[2]
        with tempfile.TemporaryDirectory() as directory:
            summary = Path(directory) / 'summary'
            lookup = Path(directory) / 'lookup'
            output = Path(directory) / 'outputs'
            gh = Path(directory) / 'gh'
            # Put an executable stub first on PATH. The shell under test is
            # extracted unchanged from the workflow, with no driver prepended.
            gh.write_text(f'#!{bash}\n' + r'''printf '%s\n' "$*" >> "$LOOKUP_LOG"
[ "$#" -eq 4 ] && [ "$1" = api ] &&
  [ "$3" = --jq ] && [ "$4" = .permission ] || exit 2
case "$2" in
  "repos/$REPO/collaborators/$PR_AUTHOR/permission")
    [ -n "$PR_AUTHOR" ] || exit 2
    lookup_permission=$AUTHOR_PERMISSION
    lookup_exit=$AUTHOR_LOOKUP_EXIT ;;
  "repos/$REPO/collaborators/$MERGED_BY/permission")
    [ -n "$MERGED_BY" ] || exit 2
    lookup_permission=$MERGER_PERMISSION
    lookup_exit=$MERGER_LOOKUP_EXIT ;;
  *) exit 2 ;;
esac
if [ -n "$lookup_permission" ]; then printf '%s\n' "$lookup_permission"; fi
exit "$lookup_exit"
''')
            gh.chmod(0o755)
            env = {
                'PATH': directory + os.pathsep + os.environ.get('PATH', '/usr/bin:/bin'),
                'GITHUB_STEP_SUMMARY': str(summary), 'LOOKUP_LOG': str(lookup),
                'GITHUB_OUTPUT': str(output),
                'EVENT': 'push', 'REPO': 'pineforge-4pass/pineforge-engine',
                'HEAD_REPO': 'pineforge-4pass/pineforge-engine', 'HEAD_IS_FORK': 'false',
                'ASSOCIATION': 'MEMBER', 'PR_AUTHOR': 'author',
                'MERGED_BY': 'merger',
                'ALLOWED_BOTS': 'dependabot[bot] pineforge-app[bot]',
                'AUTHOR_PERMISSION': 'none', 'AUTHOR_LOOKUP_EXIT': '0',
                'MERGER_PERMISSION': 'write', 'MERGER_LOOKUP_EXIT': '0',
            }
            env.update(overrides)
            result = subprocess.run(
                [bash, '--noprofile', '--norc', '-eo', 'pipefail', '-c',
                 job_script(workflow, 'promote-guard', PROMOTION_AUTHORIZATION_STEP)],
                env=env, capture_output=True, text=True)
            return (result, summary.read_text() if summary.exists() else '',
                    lookup.read_text() if lookup.exists() else '',
                    output.read_text() if output.exists() else '')

    def test_promotion_guard_accepts_only_authorised_merges_and_dispatches(self):
        cases = [({'ASSOCIATION': association}, ('merger',))
                 for association in ('OWNER', 'MEMBER', 'COLLABORATOR')]
        cases += [({'ASSOCIATION': 'NONE', 'PR_AUTHOR': bot}, ('merger',))
                  for bot in ('dependabot[bot]', 'pineforge-app[bot]')]
        cases += [({'MERGER_PERMISSION': permission}, ('merger',))
                  for permission in ('admin', 'maintain', 'write')]
        cases += [({'ASSOCIATION': 'CONTRIBUTOR', 'AUTHOR_PERMISSION': permission},
                   ('author', 'merger'))
                  for permission in ('admin', 'maintain', 'write')]
        cases += [({'MERGED_BY': bot, 'MERGER_LOOKUP_EXIT': '1'}, ())
                  for bot in ('dependabot[bot]', 'pineforge-app[bot]')]
        cases.append(({'EVENT': 'workflow_dispatch', 'HEAD_REPO': 'outside/fork',
                       'HEAD_IS_FORK': 'true', 'ASSOCIATION': 'NONE', 'PR_AUTHOR': 'outsider',
                       'MERGED_BY': '', 'AUTHOR_LOOKUP_EXIT': '1',
                       'MERGER_LOOKUP_EXIT': '1'}, ()))
        for overrides, usernames in cases:
            with self.subTest(overrides=overrides):
                result, summary, lookup, output = self.promotion_guard_result(**overrides)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertIn('authz: allowed (', summary)
                self.assertNotIn('REFUSED', summary)
                self.assertEqual(output, 'ok=true\n')
                self.assertEqual(lookup, ''.join(
                    f'api repos/pineforge-4pass/pineforge-engine/collaborators/{username}/permission '
                    '--jq .permission\n' for username in usernames))
        # No merger may be omitted after a push resolved one merged PR.
        # Unmerged PRs now defer in resolution, before this authorization step.
        for author, usernames in (({}, ()), ({'ASSOCIATION': 'CONTRIBUTOR',
                                             'AUTHOR_PERMISSION': 'write'}, ('author',))):
            with self.subTest(unmerged_author=author):
                result, summary, lookup, output = self.promotion_guard_result(
                    MERGED_BY='', MERGER_LOOKUP_EXIT='1', **author)
                self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                self.assertEqual(summary, 'authz: REFUSED: push merger is empty\n')
                self.assertEqual(output, '')
                self.assertEqual(lookup, ''.join(
                    f'api repos/pineforge-4pass/pineforge-engine/collaborators/{username}/permission '
                    '--jq .permission\n' for username in usernames))

    def test_promotion_guard_refuses_foreign_heads_authors_mergers_and_lookup_errors(self):
        cases = [
            ({'HEAD_REPO': 'outside/fork'}, 'pull request from another repository (outside/fork)', ()),
            ({'HEAD_REPO': 'outside/fork', 'HEAD_IS_FORK': 'true', 'ASSOCIATION': 'OWNER'},
             'pull request from another repository (outside/fork)', ()),
            ({'HEAD_REPO': 'outside/fork', 'HEAD_IS_FORK': 'true', 'ASSOCIATION': 'COLLABORATOR'},
             'pull request from another repository (outside/fork)', ()),
            ({'HEAD_REPO': 'outside/fork', 'PR_AUTHOR': 'dependabot[bot]', 'ASSOCIATION': 'NONE'},
             'pull request from another repository (outside/fork)', ()),
            ({'HEAD_REPO': ''}, 'pull request from another repository (unknown)', ()),
            ({'HEAD_IS_FORK': 'true'}, 'pull request from a fork', ()),
            ({'HEAD_IS_FORK': 'true', 'MERGED_BY': 'pineforge-app[bot]'}, 'pull request from a fork', ()),
            ({'HEAD_IS_FORK': ''}, 'pull request from a fork', ()),
            ({'HEAD_IS_FORK': 'true', 'PR_AUTHOR': 'pineforge-app[bot]', 'ASSOCIATION': 'NONE'},
             'pull request from a fork', ()),
            ({'HEAD_REPO': 'outside/fork', 'HEAD_IS_FORK': 'true',
              'ASSOCIATION': 'CONTRIBUTOR', 'AUTHOR_PERMISSION': 'write'},
             'pull request from another repository (outside/fork)', ()),
            ({'HEAD_IS_FORK': 'true', 'ASSOCIATION': 'CONTRIBUTOR', 'AUTHOR_PERMISSION': 'write'},
             'pull request from a fork', ()),
            ({'ASSOCIATION': 'NONE', 'PR_AUTHOR': 'outsider'},
             "author outsider (NONE) has permission 'none', not write, and is not an allowlisted bot",
             ('outsider',)),
            ({'ASSOCIATION': 'NONE', 'PR_AUTHOR': 'outsider', 'MERGED_BY': 'pineforge-app[bot]'},
             "author outsider (NONE) has permission 'none', not write, and is not an allowlisted bot",
             ('outsider',)),
            ({'ASSOCIATION': 'UNKNOWN', 'PR_AUTHOR': 'outsider'},
             "author outsider (UNKNOWN) has permission 'none', not write, and is not an allowlisted bot",
             ('outsider',)),
            ({'ASSOCIATION': 'CONTRIBUTOR', 'PR_AUTHOR': 'another[bot]'},
             "author another[bot] (CONTRIBUTOR) has permission 'none', not write, and is not an allowlisted bot",
             ('another[bot]',)),
            ({'ASSOCIATION': '', 'PR_AUTHOR': ''}, 'pull request author association is empty', ()),
            ({'ASSOCIATION': '', 'AUTHOR_PERMISSION': 'write'},
             'pull request author association is empty', ()),
            ({'PR_AUTHOR': ''}, 'pull request author is empty', ()),
            ({'REPO': '', 'HEAD_REPO': ''}, 'repository is empty', ()),
            ({'MERGED_BY': ''}, 'push merger is empty', ()),
            ({'ASSOCIATION': 'CONTRIBUTOR', 'AUTHOR_PERMISSION': 'write', 'MERGER_PERMISSION': 'read'},
             "push merger merger has permission 'read', not write", ('author', 'merger')),
        ]
        cases += [({'ASSOCIATION': 'CONTRIBUTOR', 'AUTHOR_PERMISSION': permission},
                   f"author author (CONTRIBUTOR) has permission '{permission}', not write, "
                   "and is not an allowlisted bot", ('author',))
                  for permission in ('read', 'triage', 'none', '')]
        cases.append(({'ASSOCIATION': 'CONTRIBUTOR', 'AUTHOR_PERMISSION': '', 'AUTHOR_LOOKUP_EXIT': '1'},
                      "author author (CONTRIBUTOR) has permission 'none', not write, "
                      "and is not an allowlisted bot", ('author',)))
        cases.append(({'ASSOCIATION': 'CONTRIBUTOR', 'AUTHOR_PERMISSION': 'write', 'AUTHOR_LOOKUP_EXIT': '1'},
                      "author author (CONTRIBUTOR) has permission 'write\nnone', not write, "
                      "and is not an allowlisted bot", ('author',)))
        cases += [({'MERGER_PERMISSION': permission},
                   f"push merger merger has permission '{permission}', not write", ('merger',))
                  for permission in ('read', 'triage', 'none', '')]
        cases.append(({'MERGER_PERMISSION': '', 'MERGER_LOOKUP_EXIT': '1'},
                      "push merger merger has permission 'none', not write", ('merger',)))
        # Even a failed call that printed 'write' must refuse.
        cases.append(({'MERGER_PERMISSION': 'write', 'MERGER_LOOKUP_EXIT': '1'},
                      "push merger merger has permission 'write\nnone', not write", ('merger',)))
        cases += [({'EVENT': event},
                   f'event {event} does not run baseline promotion '
                   '(only push and workflow_dispatch are allowed)', ())
                  for event in ('pull_request', 'pull_request_target', 'workflow_run', 'schedule', '')]
        for overrides, message, usernames in cases:
            with self.subTest(overrides=overrides):
                result, summary, lookup, output = self.promotion_guard_result(**overrides)
                self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                self.assertIn('::error title=authz::' + message, result.stdout)
                self.assertIn('authz: REFUSED: ' + message, summary)
                self.assertNotIn('authz: allowed', summary)
                self.assertEqual(output, '')
                self.assertEqual(lookup, ''.join(
                    f'api repos/pineforge-4pass/pineforge-engine/collaborators/{username}/permission '
                    '--jq .permission\n' for username in usernames))

    def test_promotion_guard_decisions_detect_disabled_refusals_in_real_workflow(self):
        original = self.ci_sources()
        run_block = '        run: |\n' + ''.join(
            '          ' + line + '\n'
            for line in job_script(original[2], 'promote-guard',
                                    PROMOTION_AUTHORIZATION_STEP).splitlines())
        fail = ('          fail() { echo "::error title=authz::$1"; '
                'echo "authz: REFUSED: $1" >> "$GITHUB_STEP_SUMMARY"; exit 1; }\n')
        cases = (
            ('guard script replaced by exit 0', run_block,
             '        run: |\n          exit 0\n',
             {'HEAD_REPO': 'outside/fork', 'HEAD_IS_FORK': 'true'}),
            ('fail made a no-op', fail, '          fail() { :; }\n',
             {'HEAD_IS_FORK': 'true'}),
            ('fork check deleted',
             '              [ "$HEAD_IS_FORK" = "false" ] || fail "pull request from a fork"\n',
             '', {'HEAD_IS_FORK': 'true'}),
            ('head repository check deleted',
             '              [ "$HEAD_REPO" = "$REPO" ] || fail "pull request from another repository (${HEAD_REPO:-unknown})"\n',
             '', {'HEAD_REPO': 'outside/fork', 'HEAD_IS_FORK': 'false'}),
            ('green exit before head and author checks', '            push)\n',
             '            push)\n              exit 0\n',
             {'HEAD_REPO': 'outside/fork', 'HEAD_IS_FORK': 'true'}),
        )
        for name, before, after, overrides in cases:
            with self.subTest(mutation=name):
                baseline, _, _, _ = self.promotion_guard_result(**overrides)
                self.assertEqual(baseline.returncode, 1, baseline.stdout + baseline.stderr)
                changed = original.copy()
                changed[2] = in_step(changed[2], 'promote-guard',
                                     PROMOTION_AUTHORIZATION_STEP, before, after)
                self.assertNotEqual(changed[2], original[2])
                self.assertIn('baseline promotion must start with the pinned read-only promote-guard',
                              ci_workflow_findings(*changed))
                result, _, _, _ = self.promotion_guard_result(
                    workflow=changed[2], **overrides)
                # Each disabled refusal must change a required exit 1 into
                # exit 0; an unrelated shell error is not evidence.
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertNotEqual(result.returncode, baseline.returncode)

    def test_promotion_guard_decisions_detect_author_lookup_mutations(self):
        original = self.ci_sources()
        author_lookup = ('                      perm=$(gh api "repos/$REPO/collaborators/$PR_AUTHOR/permission" '
                         '--jq .permission 2>/dev/null || echo none)\n')
        cases = (
            ('author lookup deleted', '', {'ASSOCIATION': 'CONTRIBUTOR', 'AUTHOR_PERMISSION': 'write'},
             0, 1),
            ('failed author lookup passes', author_lookup.replace('|| echo none)', '|| echo write)'),
             {'ASSOCIATION': 'CONTRIBUTOR', 'AUTHOR_PERMISSION': '', 'AUTHOR_LOOKUP_EXIT': '1'},
             1, 0),
        )
        for name, replacement, overrides, expected, mutated_expected in cases:
            with self.subTest(mutation=name):
                baseline, _, _, _ = self.promotion_guard_result(**overrides)
                self.assertEqual(baseline.returncode, expected, baseline.stdout + baseline.stderr)
                changed = original.copy()
                changed[2] = in_job(changed[2], 'promote-guard', author_lookup, replacement)
                self.assertNotEqual(changed[2], original[2])
                self.assertIn('baseline promotion must start with the pinned read-only promote-guard',
                              ci_workflow_findings(*changed))
                result, _, _, _ = self.promotion_guard_result(workflow=changed[2], **overrides)
                self.assertEqual(result.returncode, mutated_expected, result.stdout + result.stderr)
                self.assertNotEqual(result.returncode, baseline.returncode)

    def test_promotion_guard_decisions_detect_merger_lookup_mutations(self):
        original = self.ci_sources()
        lookup = ('                  perm=$(gh api "repos/$REPO/collaborators/$MERGED_BY/permission" '
                  '--jq .permission 2>/dev/null || echo none)\n')
        cases = (
            ('merger lookup deleted', '', {'MERGER_PERMISSION': 'write'}, 0, 1),
            ('failed merger lookup passes', lookup.replace('|| echo none)', '|| echo write)'),
             {'MERGER_PERMISSION': '', 'MERGER_LOOKUP_EXIT': '1'}, 1, 0),
        )
        for name, replacement, overrides, expected, mutated_expected in cases:
            with self.subTest(mutation=name):
                baseline, _, _, _ = self.promotion_guard_result(**overrides)
                self.assertEqual(baseline.returncode, expected, baseline.stdout + baseline.stderr)
                changed = original.copy()
                changed[2] = in_step(changed[2], 'promote-guard',
                                     PROMOTION_AUTHORIZATION_STEP, lookup, replacement)
                self.assertIn('baseline promotion must start with the pinned read-only promote-guard',
                              ci_workflow_findings(*changed))
                result, _, _, _ = self.promotion_guard_result(workflow=changed[2], **overrides)
                self.assertEqual(result.returncode, mutated_expected, result.stdout + result.stderr)
                self.assertNotEqual(result.returncode, baseline.returncode)

    def test_promotion_guard_crash_cannot_report_authorization(self):
        original = self.ci_sources()
        changed = original.copy()
        changed[2] = in_step(changed[2], 'promote-guard', PROMOTION_AUTHORIZATION_STEP,
                             '          set -euo pipefail\n',
                             '          set -euo pipefail\n          exit 37\n')
        self.assertIn('baseline promotion must start with the pinned read-only promote-guard',
                      ci_workflow_findings(*changed))
        result, summary, lookup, output = self.promotion_guard_result(workflow=changed[2])
        self.assertEqual(result.returncode, 37, result.stdout + result.stderr)
        self.assertNotIn('authz: allowed', summary)
        self.assertEqual(lookup, '')
        self.assertEqual(output, '')

    def test_promotion_guard_pins_api_facts_refusals_and_job_outputs(self):
        original = self.ci_sources()
        guard = _jobs(original[2])['promote-guard']
        expected_if = ("${{ needs.promote-guard.result == 'success' && "
                       "needs.promote-guard.outputs.ok == 'true' }}")
        self.assertEqual(ci_preflight._job_values(_jobs(original[2])['promote'], 'if'), [expected_if])
        expected_outputs = ['ok: ${{ steps.authorize.outputs.ok }}']
        expected_outputs += [f'{key}: ${{{{ steps.pr.outputs.{key} }}}}'
                             for key in ('merge_sha', 'head_sha', 'pr_number', 'pr_url', 'merged_at')]
        self.assertEqual(ci_preflight._job_values(guard, 'outputs'), [' '.join(expected_outputs)])
        finding = 'baseline promotion must start with the pinned read-only promote-guard'
        for before, after in (
                ('          [ "$REF" = refs/heads/main ] || fail "baseline promotion requires refs/heads/main"\n', ''),
                # expectation corrected: the shared blank-input test -> the five
                # format checks, because each dispatch input now has its own check
                # and that loop is gone.
                ('[[ "$INPUT_MERGE_SHA" =~ ^[0-9a-f]{40}$ ]]', 'true'),
                ('[[ "$INPUT_HEAD_SHA" =~ ^[0-9a-f]{40}$ ]]', 'true'),
                ('[[ "$INPUT_PR_NUMBER" =~ ^[1-9][0-9]*$ ]]', 'true'),
                ('[ "$INPUT_PR_URL" = "$expected_pr_url" ]', 'true'),
                ('[[ "$INPUT_MERGED_AT" =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$ ]]',
                 'true'),
                ('except (ValueError, RecursionError):', 'except ValueError:'),
                ('or any(ord(char) < 32 for char in obj)', 'or False'),
                ('not isinstance(obj, str) or not obj.strip()', 'False'),
                ('if type(number) is not int or number <= 0:', 'if False:'),
                ('if not re.fullmatch(r"[0-9a-f]{40}", sha):', 'if False:'),
                ('["gh", "api", f"repos/{os.environ[\'REPO\']}/pulls/{number}"]',
                 '["gh", "api", f"repos/{os.environ[\'REPO\']}/pulls/1"]'),
                ('check=True, capture_output=True, text=True', 'check=False, capture_output=True, text=True'),
                ('except (subprocess.CalledProcessError, OSError, ValueError, RecursionError):',
                 'except ValueError:'),
                ('pr.get("number") != number', 'False'),
                ('type(pr.get("number")) is not int', 'False'),
                ('pr.get("state") != "closed"', 'False'),
                ('pr.get("merged") is not True', 'False'),
                ('pr.get("merge_commit_sha") != sha', 'False'),
                ('field(pr, "base", "ref") != "main"', 'False'),
                ('field(pr, "head", "sha") != field(selected, "head", "sha")', 'False'),
                ('field(pr, "merged_at") != field(selected, "merged_at")', 'False'),
                ('if not re.fullmatch(r"[0-9a-f]{40}", head_sha):', 'if False:'),
                ('if type(fork) is not bool:', 'if False:'),
                ('"merged_by": field(pr, "merged_by", "login")',
                 '"merged_by": field(pr, "user", "login")'),
                ('              raise SystemExit(1)\n', '              raise SystemExit(0)\n')):
            with self.subTest(api_refusal=before):
                changed = original.copy()
                changed[2] = in_step(changed[2], 'promote-guard', 'Resolve the merged PR', before, after)
                self.assertIn(finding, ci_workflow_findings(*changed))
        for key in ('merge_sha', 'head_sha', 'pr_number', 'pr_url', 'merged_at'):
            with self.subTest(job_output=key):
                changed = original.copy()
                changed[2] = in_job(changed[2], 'promote-guard',
                                    f'      {key}: ${{{{ steps.pr.outputs.{key} }}}}\n', '')
                self.assertIn(finding, ci_workflow_findings(*changed))

    def test_build_matrix_keeps_one_pr_smoke_and_every_full_event_leg(self):
        original, others = self.ci_sources(), self.other_sources()
        self.assertEqual(ci_workflow_findings(*original, others=others), [])
        for job, build_type in (('build', 'Release'), ('build-debug', 'Debug')):
            body = _jobs(self.gke())[job]
            self.assertEqual(ci_preflight._job_block(body, 'strategy'), [])
            self.assertIn(f'-DCMAKE_BUILD_TYPE={build_type}', body)
            for axes in ('        build_type: [Release, Debug]\n',
                         '        os: [macos-26]\n',
                         '        exclude: []\n', '        include: []\n',
                         '        event: ["${{ github.event_name }}"]\n'):
                self.assertIn(f'gke-pr.yml {job} must remain one fixed proof job',
                              self.gke_mutated_findings(job, '    steps:\n',
                                  '    strategy:\n      matrix:\n' + axes + '    steps:\n'))
        # ci-post's smoke legs: one job per hosted platform, each exactly the
        # Release and Debug cells of that platform (every CI round fits 15 minutes).
        mutations = []
        for job in ('smoke', 'smoke-arm'):
            # A missing, duplicated or extra build type, or no build-type axis at all.
            for after in ('        build_type: [Release]\n', '        build_type: [Debug]\n',
                          '        build_type: [Release, Debug, Debug]\n',
                          '        build_type: [Release, Debug, RelWithDebInfo]\n', ''):
                mutations.append((6, job, '        build_type: [Release, Debug]\n', after))
            for extra in ('        event: ["${{ github.event_name }}"]\n',
                          '        exclude: []\n', '        include: []\n',
                          '        os: [ubuntu-24.04]\n',
                          '        os: [ubuntu-24.04-arm, ubuntu-24.04]\n'):
                mutations.append((6, job, '      matrix:\n', '      matrix:\n' + extra))
            for build_type in ('Release', 'Debug'):
                mutations.append((6, job, '      matrix:\n',
                                  '      matrix:\n        exclude:\n'
                                  f'          - build_type: {build_type}\n'))
        for index, job, before, after in mutations:
            with self.subTest(workflow=CI_SOURCES[index], job=job, before=before, after=after):
                changed = original.copy()
                changed[index] = in_job(changed[index], job, before, after)
                self.assertNotEqual(changed[index], original[index])
                platform = 'ubuntu-24.04-arm' if job == 'smoke-arm' else 'ubuntu-24.04'
                self.assertIn(f'ci-post.yml {job} must select exactly Release and Debug on {platform}',
                              ci_workflow_findings(*changed, others=others))

    def test_smoke_jobs_refuse_a_machine_other_than_their_platform(self):
        # Each smoke job names its hosted platform in its check name and its machine
        # guard fails on any other machine: amd64 for smoke, arm64 for smoke-arm.
        post = self.ci_sources()[6]
        self.assertEqual(ci_workflow_findings(*self.ci_sources(), others=self.other_sources()), [])
        machines = ('x86_64', 'aarch64', 'arm64', 'amd64', 'i686', 'armv7l', '')
        for job, arch, machine, other, platform in (
                ('smoke', 'amd64', 'x86_64', 'aarch64', 'ubuntu-24.04'),
                ('smoke-arm', 'arm64', 'aarch64', 'x86_64', 'ubuntu-24.04-arm')):
            name = f'Require the {arch} machine'
            script = job_script(post, job, name)
            self.assertEqual(script, f'test "$(uname -m)" = {machine}\n')
            with tempfile.TemporaryDirectory() as directory:
                # A fake uname first on PATH answers -m with the machine under test.
                fake = Path(directory) / 'uname'
                fake.write_text('#!/bin/sh\nprintf \'%s\\n\' "$FAKE_MACHINE"\n')
                fake.chmod(0o755)
                for actual in machines:
                    with self.subTest(job=job, machine=actual):
                        result = subprocess.run(
                            ['bash', '-e', '-c', script], capture_output=True, text=True,
                            env={'PATH': directory + os.pathsep + os.environ.get('PATH', '/usr/bin:/bin'),
                                 'FAKE_MACHINE': actual})
                        self.assertEqual(result.returncode == 0, actual == machine,
                                         result.stdout + result.stderr)
            guard = ci_preflight._step_named(ci_preflight._steps(_jobs(post)[job]),
                                             '      - name: ' + name) + '\n'
            self.assertIn(guard, _jobs(post)[job])
            finding = f'{job} must fail unless the machine is {machine} ({platform})'
            for after in ('',
                          guard.replace(f'= {machine}\n', f'= {other}\n'),
                          guard.replace(f'= {machine}\n', f'= {machine} || true\n'),
                          guard.replace(f'test "$(uname -m)" = {machine}', 'uname -m'),
                          guard.replace(name, f'Require the {platform} image'),
                          guard.replace(f'        if: {ci_preflight.AUTHZ_SUCCESS}\n', ''),
                          guard.replace(f'        if: {ci_preflight.AUTHZ_SUCCESS}\n',
                                        f'        if: {ci_preflight.AUTHZ_FULL_SUCCESS}\n'),
                          guard + guard):
                with self.subTest(job=job, guard=after):
                    self.assertNotEqual(after, guard)
                    self.assertIn(finding, self.mutated_file_findings(6, job, guard, after))

    def test_ci_split_requires_every_home_trigger_without_path_filters(self):
        ci = self.ci_sources()[0]
        self.assertEqual(ci_preflight._events(ci), {'pull_request'})
        mutations = [
            (6, '  push:\n    branches: [main]\n', ''),
            (0, '  pull_request:\n', ''),
            (6, "  schedule:\n    - cron: '30 1 * * *'\n", ''),
            (6, '  workflow_dispatch:\n', ''),
            # The dispatch trigger takes no inputs: the full native profiles and
            # their cold-cache proof run in the lab's verify, not in ci-post.
            (6, '  workflow_dispatch:\n', '  workflow_dispatch:\n    inputs:\n      cold_native_cache:\n'
             '        description: Run full native profiles without compiler or libcurl caches\n'
             '        type: boolean\n        default: false\n'),
            (6, '    branches: [main]\n', '    branches: [other]\n'),
            (6, '    branches: [main]\n', '    branches: [main]\n    paths: [src/**]\n'),
            (6, '    branches: [main]\n', '    branches: [main]\n    paths-ignore: [scripts/**]\n'),
            (6, "    - cron: '30 1 * * *'\n", "    - cron: '30 1 * * 0'\n"),
            (0, '  pull_request:\n', '  pull_request:\n    paths: [src/**]\n'),
            (0, '  pull_request:\n', '  pull_request:\n  release:\n'),
            (0, '  pull_request:\n', '  pull_request:\n  push:\n'),
            (6, 'on:\n', 'on:\n  pull_request:\n'),
        ]
        for index, before, after in mutations:
            with self.subTest(replacement=after, removed=before):
                findings = self.mutated_file_findings(index, None, before, after)
                self.assertIn(f'{Path(CI_SOURCES[index]).name} must keep its exact '
                              + ('unfiltered PR' if index == 0 else 'main push, nightly and manual') + ' triggers',
                              findings)

    def test_ci_split_requires_ready_for_review(self):
        self.assertEqual(ci_workflow_findings(*self.ci_sources(), others=self.other_sources()), [])
        findings = self.mutated_file_findings(0, None,
            '    types: [opened, synchronize, reopened, ready_for_review, converted_to_draft]\n',
            '    types: [opened, synchronize, reopened, converted_to_draft]\n')
        self.assertIn('ci.yml must keep its exact unfiltered PR triggers', findings)
        self.assertIn('ci.yml must run on every pull_request without event filters', findings)

    def test_ci_split_requires_converted_to_draft(self):
        self.assertEqual(ci_workflow_findings(*self.ci_sources(), others=self.other_sources()), [])
        findings = self.mutated_file_findings(0, None,
            '    types: [opened, synchronize, reopened, ready_for_review, converted_to_draft]\n',
            '    types: [opened, synchronize, reopened, ready_for_review]\n')
        self.assertIn('ci.yml must keep its exact unfiltered PR triggers', findings)
        self.assertIn('ci.yml must run on every pull_request without event filters', findings)

    def test_ci_split_requires_separate_draft_and_ready_concurrency_groups(self):
        self.assertEqual(ci_workflow_findings(*self.ci_sources(), others=self.other_sources()), [])
        findings = self.mutated_file_findings(0, None,
            '  cancel-in-progress: true\n', '  cancel-in-progress: false\n')
        self.assertIn('ci.yml must retain its PR concurrency group and cancellation', findings)
        self.assertIn('gke-pr.yml must cancel superseded runs for the same PR',
                      self.gke_mutated_findings(
                          None, '  group: gke-pr-${{ github.event.pull_request.number }}\n',
                          '  group: gke-pr\n'))
        for before, after in (
                ('test "$DRAFT" = false', 'true'),
                ('test "$draft" = false', 'true')):
            self.assertIn('gke-pr.yml admit must refuse drafts and stale or unauthorized identities',
                          self.gke_mutated_findings('admit', before, after))

    def test_ci_split_requires_draft_guards_on_every_pr_suite_job(self):
        self.assertEqual(ci_workflow_findings(*self.ci_sources(), others=self.other_sources()), [])
        for job in ('preflight', 'build', 'build-debug', 'build-arm', 'corpus-parity-subset'):
            with self.subTest(job=job):
                self.assertIn(f'gke-pr.yml {job} must follow admission and keep its path policy',
                              self.gke_mutated_findings(
                                  job, "needs.admit.outputs.allowed == 'true'", 'true'))

    def test_admission_preserves_false_payload_booleans_and_identity_refusals(self):
        identity = ci_preflight._step_named(ci_preflight._steps(_jobs(self.gke())['admit']),
                                             '        id: identity')
        env = '\n'.join(ci_preflight._step_block(identity, 'env')[1:])
        self.assertEqual(ci_preflight._job_values(env, 'DRAFT'),
                         ['${{ toJSON(github.event.pull_request.draft) }}'])
        self.assertEqual(ci_preflight._job_values(env, 'HEAD_IS_FORK'),
                         ['${{ toJSON(github.event.pull_request.head.repo.fork) }}'])
        for before, after in (
                ('exit 1; }', ':; }'),
                ('for login in "$PR_AUTHOR" "$TRIGGERING_ACTOR" "$ACTOR"; do',
                 'for login in "$PR_AUTHOR"; do'),
                ('admin|maintain|write) ;;', 'admin|maintain|write|read) ;;'),
                ('test "$live_head" = "$HEAD_SHA"', 'true'),
                ('test "$state" = open', 'true'),
                ('test "$live_base" = main', 'true'),
                ('test "$live_repo" = "$REPO"', 'true')):
            with self.subTest(before=before):
                self.assertIn('gke-pr.yml admit must refuse drafts and stale or unauthorized identities',
                              self.gke_mutated_findings('admit', before, after))

    def test_ci_split_refuses_deleting_or_renaming_every_job(self):
        ci = self.ci_sources()[0]
        self.assertEqual(set(_jobs(ci)), set(CI_JOB_IDS))
        for job in CI_JOB_IDS:
            block = '  ' + job + ':' + _jobs(ci)[job]
            for before, after in ((block, ''), (f'  {job}:\n', f'  {job}-renamed:\n')):
                with self.subTest(job=job, replacement=after):
                    findings = self.mutated_file_findings(0, None, before, after)
                    self.assertIn(f'ci.yml is missing job {job}', findings)
        self.assertIn('ci.yml must start with the verbatim canon authz job',
                      self.mutated_file_findings(0, 'authz', '    name: authz\n',
                                                  '    name: renamed\n'))
        admission = self.gke()
        self.assertEqual(set(_jobs(admission)), set(GKE_PR_JOB_IDS))
        for job in GKE_PR_JOB_IDS:
            block = '  ' + job + ':' + _jobs(admission)[job]
            for before, after in ((block, ''), (f'  {job}:\n', f'  {job}-renamed:\n')):
                with self.subTest(job=job, replacement=after):
                    findings = self.gke_mutated_findings(None, before, after)
                    if job == 'build-arm':
                        # The arm job is the one optional job: without it the OLD
                        # variant applies, so no "missing job" finding. Dropping or
                        # renaming only this job still leaves the NEW outputs and
                        # needs behind, a hybrid that must be refused.
                        self.assertNotIn(f'gke-pr.yml is missing job {job}', findings)
                        self.assertTrue(findings)
                    else:
                        self.assertIn(f'gke-pr.yml is missing job {job}', findings)
            self.assertIn(f'gke-pr.yml {job} must keep its default check name',
                          self.gke_mutated_findings(
                              job, '    runs-on:', '    name: renamed\n    runs-on:'))

    def test_ci_split_refuses_heavy_pr_reentry_and_lost_full_events(self):
        ci = self.ci_sources()[6]
        self.assertEqual(set(_jobs(ci)), set(POST_CI_JOB_IDS))
        for job in POST_CI_JOB_IDS:
            block = '  ' + job + ':' + _jobs(ci)[job]
            for before, after in ((block, ''), (f'  {job}:\n', f'  {job}-renamed:\n')):
                with self.subTest(job=job, replacement=after):
                    self.assertIn(f'ci-post.yml is missing job {job}',
                                  self.mutated_file_findings(6, None, before, after))
        # Every proof job a docs-only push may skip keeps that classified skip as its
        # only condition: no event decides whether a smoke leg or the subset runs.
        for job in POST_SKIPPABLE_JOBS:
            condition, = ci_preflight._job_values(_jobs(ci)[job], 'if')
            before = f'    if: {condition}\n'
            self.assertNotIn('github.event_name', condition)
            finding = (f'{job} must start alongside preflight, after authz and changes, '
                       'and skip only its classified path policy')
            mutations = [
                '', f'    if: {ci_preflight.AUTHZ_SUCCESS}\n', '    if: false\n',
            ]
            for event in ('push', 'schedule', 'workflow_dispatch'):
                mutations += [
                    before.replace("needs.authz.result == 'success'",
                                   f"needs.authz.result == 'success' && github.event_name == '{event}'"),
                    before.replace("needs.authz.result == 'success'",
                                   f"needs.authz.result == 'success' && github.event_name != '{event}'"),
                ]
            for after in mutations:
                with self.subTest(job=job, condition=after):
                    self.assertIn(finding, self.mutated_file_findings(6, job, before, after))
        # A second reusable call must not smuggle a heavy profile onto PRs.
        extra = ('  heavy-again:\n    needs: [authz]\n'
                 '    uses: ./.github/workflows/native-live.yml\n\n')
        findings = self.mutated_file_findings(0, None, '  authz:\n', extra + '  authz:\n')
        self.assertIn('ci.yml must retain only its authz job after PR legs move to gke-pr', findings)
        self.assertIn('gke-pr.yml: reusable workflow calls are refused',
                      self.gke_mutated_findings(None, '  result:\n', extra + '  result:\n'))

    def test_preflight_tiers_partition_every_existing_stage(self):
        # Expectations are independent of SLOW_PREFLIGHT_STAGES: losing a
        # classification must not also remove its control.
        slow_names = {'verifier-tests', 'kernel-residuals-tests',
                      'unittest-shards-tests', 'run-json-harness-tests',
                      'promote-guard-lookup-tests'}
        for event in ('pull_request', 'push', 'schedule', 'workflow_dispatch'):
            for answer in ('false', 'true', ''):
                with self.subTest(event=event, answer=answer):
                    env = {'GITHUB_EVENT_NAME': event, 'PINEFORGE_VERIFIER_SLOW': answer}
                    all_stages = check_commands(ROOT, env={})
                    fast = check_commands(ROOT, env=env, tier='fast')
                    slow = check_commands(ROOT, env=env, tier='slow')
                    self.assertEqual({entry[0] for entry in slow}, slow_names)
                    self.assertTrue(fast)
                    self.assertFalse({entry[0] for entry in fast} & slow_names)
                    self.assertEqual(sorted(fast + slow), sorted(all_stages))
                    self.assertEqual(len({entry[0] for entry in fast + slow}), len(all_stages))
                    self.assertTrue({'doc-lint', 'doc-anchors',
                                     'runner-allowlist',
                                     'ci-workflow-contract', 'preflight-tests'} <=
                                    {entry[0] for entry in fast})
                    self.assertTrue({name for name, _ in ci_verify.source_guard_commands(ROOT)} <=
                                    {entry[0] for entry in fast})
                    self.assertNotIn('--class-tier', dict(slow)['verifier-tests'])
        with self.assertRaises(ValueError):
            check_commands(ROOT, tier='missing')

    def test_github_only_preflight_runs_only_workflow_contract_stages(self):
        expected = {'shellcheck-version', 'actionlint-runner-labels', 'runner-allowlist', 'workflow-lint',
                    'ci-workflow-contract', 'docs-workflow-contract', 'docs-workflow-contract-tests',
                    'public-text-added-tests', 'public-text-added'}
        plan = check_commands(ROOT, tier='github-only')
        self.assertEqual({name for name, _ in plan}, expected)
        self.assertEqual(len(plan), len(expected))
        self.assertTrue({plan_name for plan_name, _ in plan} <=
                        {name for name, _ in check_commands(ROOT, tier='fast')})
        original = self.ci_sources()[5]
        self.assertEqual(ci_preflight.docs_workflow_findings(original), [])
        for after in ('  pull_request: {}\n',
                      "  pull_request:\n    paths-ignore: ['.github/**', 'scripts/**']\n"):
            changed = original.replace(ci_preflight.DOCS_PR_TRIGGER, after, 1)
            self.assertNotEqual(changed, original, 'the mutation must change the trigger')
            self.assertIn('docs.yml must exclude only .github-only PRs from documentation builds',
                          ci_preflight.docs_workflow_findings(changed))

    def test_preflight_split_refuses_slow_stages_on_pr_and_missing_deferred_stages(self):
        for tier in ('all', 'fast', 'slow', 'github-only', ''):
            findings = self.gke_mutated_findings(
                'preflight', '--tier "$TIER"', '--tier ' + tier)
            self.assertIn('gke-pr.yml preflight must run the selected fast or github-only tier', findings)
        # ci-post runs only the fast tier: every CI round fits 15 minutes, and the
        # deferred (slow) stages run in the lab's preflight step on the exact head tree.
        for tier in ('all', 'slow', 'github-only', ''):
            findings = self.mutated_file_findings(6, 'preflight', '--tier fast',
                                                  f'--tier {tier}' if tier else '')
            self.assertIn('preflight must invoke only its fast stage plan', findings)
        for after in (
                '          sudo apt-get update\n          cmake --build build\n',
                '          sudo apt-get update\n          python3 -m pip install pytest\n',
                '          sudo apt-get update\n          rustup toolchain install stable\n'):
            findings = self.gke_mutated_findings(
                'preflight', '          sudo apt-get update\n', after)
            self.assertIn('gke-pr.yml preflight must contain only checkout, linters and source checks', findings)
        for step in (
                '      - run: cmake --build build\n',
                '      - uses: actions/setup-python@a26af69be951a213d495a4c3e4e4022e16d87065 # v5.6.0\n',
                '      - run: python3 scripts/ci_verify.py release\n'):
            findings = self.gke_mutated_findings('preflight', '    steps:\n',
                                                 '    steps:\n' + step)
            self.assertIn('gke-pr.yml preflight must contain only checkout, linters and source checks', findings)

    def test_ci_smoke_refuses_missing_builds_or_wrong_ctest_selection(self):
        mutations = [
            ('-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_BUILD_TYPE=Debug'),
            ('--target pineforge_pr_smoke', '--target pineforge'),
            (f'          cmake --build build --target pineforge_pr_smoke --parallel {CORES}\n', ''),
            ("-L '^fast$'", "-L '^slow$'"),
            ("-L '^fast$'", ''),
            ('--no-tests=error', ''),
            ('--parallel ' + CORES, '--parallel 4'),
            ('ctest --test-dir build', 'ctest --test-dir build --include-label fast'),
        ]
        for before, after in mutations:
            with self.subTest(replacement=after):
                findings = self.gke_mutated_findings('build', before, after)
                self.assertIn('gke-pr.yml build must run its complete fast Release smoke', findings)
        findings = self.gke_mutated_findings(
            'build', '    steps:\n',
            '    steps:\n      - name: Install the CTest pytest runner\n        run: python3 -m pip install pytest\n')
        self.assertIn('gke-pr.yml build must install only its smoke dependencies', findings)

    def test_verification_steps_cannot_skip_their_home_events(self):
        for index, job, step_name, finding in (
                (6, 'preflight', 'Verify workflow wiring and source guards',
                 'preflight must invoke only its fast stage plan'),
                (6, 'smoke', 'Verify ${{ matrix.build_type }} smoke',
                 'smoke must build pineforge_pr_smoke and run the whole fast label '
                 'for its matrix build type'),
                (6, 'smoke-arm', 'Verify ${{ matrix.build_type }} smoke',
                 'smoke-arm must build pineforge_pr_smoke and run the whole fast label '
                 'for its matrix build type'),
                (6, 'sanitizers', 'Verify the sanitizer smoke',
                 "sanitizers must run the ASan and UBSan smoke with the full profile's "
                 'flags and run options')):
            ci = self.ci_sources()[index]
            step = ci_preflight._step_named(ci_preflight._steps(_jobs(ci)[job]),
                                            '      - name: ' + step_name)
            self.assertTrue(step)
            for condition in (ci_preflight.AUTHZ_FULL_SUCCESS, '${{ false }}', ''):
                after = step.replace(f'        if: {ci_preflight.AUTHZ_SUCCESS}\n',
                                     f'        if: {condition}\n' if condition else '', 1)
                self.assertNotEqual(after, step)
                with self.subTest(job=job, condition=condition):
                    findings = self.mutated_file_findings(index, job, step, after)
                    self.assertIn(finding, findings)

    def test_ci_smoke_and_full_builds_refuse_all_actions_cache_readers_and_writers(self):
        # ci-post's three smoke legs build cold, as the PR smoke legs do.
        for name, jobs in (('gke-pr.yml', ('build', 'build-debug')),
                           ('ci-post.yml', ('smoke', 'smoke-arm', 'sanitizers'))):
            workflow = self.workflow_sources()[name]
            for job in jobs:
                self.assertNotIn('actions/cache', _jobs(workflow)[job])
                for reference in ('actions/cache/restore', 'actions/cache/save', 'actions/cache'):
                    for key in ('ccache-main', 'ccache-pr', '${{ steps.ccache-restore.outputs.cache-primary-key }}'):
                        with self.subTest(workflow=name, job=job, reference=reference, key=key):
                            step = (f'      - uses: {reference}@0057852bfaa89a56745cba8c7296529d2fc39830\n'
                                    '        with:\n          path: .ccache\n'
                                    f'          key: {key}\n          restore-keys: ccache-main-\n')
                            findings = (self.gke_mutated_findings(job, '    steps:\n', '    steps:\n' + step)
                                        if name == 'gke-pr.yml' else
                                        self.mutated_file_findings(6, job, '    steps:\n', '    steps:\n' + step))
                            finding = ('gke-pr.yml: admission legs must not use Actions cache'
                                       if name == 'gke-pr.yml' else
                                       f'{job} must build cold without an Actions cache')
                            self.assertIn(finding, findings)
        # A setup action's own cache input is a cache reader as well.
        for job in ('smoke', 'smoke-arm', 'sanitizers'):
            with self.subTest(workflow='ci-post.yml', job=job, reference='setup-python cache'):
                findings = self.mutated_file_findings(
                    6, job, "          python-version: '3.12'\n",
                    "          python-version: '3.12'\n          cache: pip\n")
                self.assertIn(f'{job} must build cold without an Actions cache', findings)

    def test_fast_label_rows_and_build_dependencies_are_pinned(self):
        cmake = self.ci_sources()[3]
        rows = ci_preflight.fast_rows(cmake)
        # expectation corrected: 11 -> 12, because PR smoke now builds and
        # selects the existing ABI layout probe alongside every prior row.
        self.assertEqual(rows, [
            'test_ringbuffer', 'test_timeframe', 'test_path_at', 'test_na_runtime',
            'test_math_sum', 'test_str_utils', 'test_ta', 'test_matrix',
            'test_native_run_spec', 'test_native_bare_host_contracts',
            'test_native_kernel_edge', 'test_abi_layout_probe'])
        mutations = [
            ('    test_ringbuffer\n', ''),
            ('    test_ringbuffer\n', '    test_ringbuffer\n    test_ringbuffer\n'),
            ('    test_ringbuffer\n', '    test_missing\n'),
            ('APPEND PROPERTY LABELS fast', 'APPEND PROPERTY LABELS slow'),
            ('add_custom_target(pineforge_pr_smoke DEPENDS ${PINEFORGE_PR_FAST_TESTS})',
             'add_custom_target(pineforge_pr_smoke DEPENDS pineforge)'),
            ('OR NOT TARGET ${_pf_fast_test}', 'OR FALSE'),
            ('if(_pf_fast_disabled OR NOT _pf_fast_skip_code STREQUAL "NOTFOUND"',
             'if(FALSE'),
        ]
        fast_block = cmake[cmake.index('set(PINEFORGE_PR_FAST_TESTS\n'):]
        for before, after in mutations:
            with self.subTest(replacement=after):
                changed_block = fast_block.replace(before, after, 1)
                self.assertNotEqual(changed_block, fast_block)
                findings = self.mutated_file_findings(3, None, fast_block, changed_block)
                self.assertIn('PR fast rows must keep one pinned CMake label list and executable build target',
                              findings)

    def test_fast_rows_refuse_removing_abi_layout_probe(self):
        sources = self.ci_sources()
        cmake = sources[3]
        finding = 'PR fast rows must keep one pinned CMake label list and executable build target'
        self.assertIn('test_abi_layout_probe', ci_preflight.fast_rows(cmake))
        self.assertNotIn(finding, ci_workflow_findings(*sources, others=self.other_sources()))
        fast_block = cmake[cmake.index('set(PINEFORGE_PR_FAST_TESTS\n'):]
        self.assertEqual(fast_block.count('    test_abi_layout_probe\n'), 1)
        changed_block = fast_block.replace('    test_abi_layout_probe\n', '', 1)
        self.assertNotEqual(changed_block, fast_block)
        self.assertNotIn('test_abi_layout_probe', ci_preflight.fast_rows(changed_block))
        findings = self.mutated_file_findings(3, None, fast_block, changed_block)
        self.assertIn(finding, findings)

    def test_fast_rows_refuse_property_writes_after_the_registration_block(self):
        sources = self.ci_sources()
        cmake = sources[3]
        finding = 'PR fast rows must keep one pinned CMake label list and executable build target'
        self.assertIn('test_ta', ci_preflight.fast_rows(cmake))
        self.assertNotIn(finding, ci_workflow_findings(*sources, others=self.other_sources()))
        self.assertNotIn(
            finding, self.mutated_file_findings(
                3, None, cmake, cmake + '\n# A comment after registration is harmless.\n'))
        for statement in (
                'set_tests_properties(test_ta PROPERTIES LABELS "cr999")',
                'set_tests_properties(test_ta PROPERTIES SKIP_RETURN_CODE 77)',
                'set_property(TEST test_ta APPEND PROPERTY LABELS "cr999")',
                'add_test(NAME test_ta_x COMMAND true)'):
            with self.subTest(statement=statement):
                findings = self.mutated_file_findings(
                    3, None, cmake, cmake + '\n' + statement + '\n')
                self.assertIn(finding, findings)

    def test_fast_rows_cannot_be_rewritten_after_validation(self):
        sources = self.ci_sources()
        block = ci_preflight.FAST_TEST_REGISTRATION
        finding = 'PR fast rows must keep one pinned CMake label list and executable build target'
        self.assertEqual(sources[3].count(block), 1)
        # A terminal block is the positive control even on the BASE tree,
        # whose real block precedes the lane includes.
        sources[3] = sources[3].replace(block, '', 1).rstrip() + '\n' + block
        self.assertNotIn(finding, ci_workflow_findings(*sources))
        for properties in ('SKIP_RETURN_CODE 1', 'LABELS "slow"'):
            with self.subTest(properties=properties):
                changed = list(sources)
                changed[3] += f'set_tests_properties(test_ta PROPERTIES {properties})\n'
                self.assertIn(finding, ci_workflow_findings(*changed))

    def test_fast_validation_cannot_precede_a_lane_include(self):
        sources = self.ci_sources()
        block = ci_preflight.FAST_TEST_REGISTRATION
        finding = 'PR fast rows must keep one pinned CMake label list and executable build target'
        self.assertEqual(sources[3].count(block), 1)
        sources[3] = sources[3].replace(block, '', 1).rstrip() + '\n' + block
        self.assertNotIn(finding, ci_workflow_findings(*sources))
        sources[3] += 'include("${CMAKE_CURRENT_SOURCE_DIR}/lanes.d/late-properties.cmake")\n'
        self.assertIn(finding, ci_workflow_findings(*sources))

    def test_reusable_heavy_profiles_keep_full_populations_and_dispatch(self):
        for before, after in (
                ('  workflow_dispatch:\n', ''),
                ('  workflow_call:\n', '  pull_request:\n  workflow_call:\n')):
            findings = self.mutated_file_findings(1, None, before, after)
            self.assertIn('native-live.yml must retain only workflow_call and workflow_dispatch', findings)
        for profile, build_dir in (('native', 'build-live'),
                                   ('live-sanitizers', 'build-live-sanitizers'),
                                   ('live-tsan', 'build-live-tsan')):
            block = f'          - profile: {profile}\n            build_dir: {build_dir}\n'
            if profile != 'native':
                block += f'            runner: {HOSTED_X86}\n'
            job = 'native-live-shards' if profile == 'native' else 'native-live'
            findings = self.mutated_file_findings(1, job, block, '')
            finding = ('native-live-shards must run exactly native shards 1..4 with fail-fast false'
                       if profile == 'native' else
                       'native-live must run both independent sanitizer profiles with fail-fast false, '
                       'the platform job maximum and no per-run budget')
            self.assertIn(finding, findings)
        # ci-post calls only the parity subset now (every CI round fits 15 minutes);
        # the full native profiles and the full parity run in the lab before merge.
        findings = self.mutated_file_findings(6, 'corpus-parity-subset', 'mode: subset', 'mode: full')
        self.assertIn('corpus-parity-subset must call corpus-parity.yml with mode subset', findings)

    def test_corpus_parity_accepts_unmodified_triggers_and_full_job_guard(self):
        sources = self.ci_sources()
        self.assertEqual(ci_preflight.corpus_parity_trigger_findings(sources[4]), [])
        self.assertEqual(ci_workflow_findings(*sources, others=self.other_sources()), [])

    def test_the_corpus_key_stands_in_its_one_step_alone(self):
        workflow = (Path(ci_preflight.__file__).resolve().parents[1]
                    / '.github/workflows/gke-pr.yml').read_text(encoding='utf-8')
        refused = 'gke-pr.yml: secrets, id-token and environment are refused'
        step = ci_preflight.CORPUS_CHECKOUT_STEP
        if step not in workflow:
            workflow = in_job(workflow, 'corpus-parity-subset', '    steps:\n', '    steps:\n' + step)
        self.assertEqual(workflow.count(step), 1)
        self.assertEqual(ci_preflight.gke_admit_workflow_findings(workflow), [])
        for title, changed in {
                'another name': workflow.replace('PINEFORGE_CORPUS_READ_KEY', 'PINEFORGE_APP_PRIVATE_KEY'),
                'the environment of a step that runs code': workflow.replace(
                    '          BUILD_DIR: build-corpus-parity-subset\n',
                    '          BUILD_DIR: build-corpus-parity-subset\n'
                    '          KEY: ${{ secrets.PINEFORGE_CORPUS_READ_KEY }}\n'),
                'another checkout': workflow.replace(step, re.sub('@[0-9a-f]{40}', '@' + '0' * 40, step)),
                'a key that stays behind': workflow.replace(
                    step, step.replace('persist-credentials: false', 'persist-credentials: true')),
                'another repository': workflow.replace(step, step.replace('/pineforge-corpus', '/pineforge-engine')),
                'twice': workflow.replace(step, step + step),
                'another job': in_job(workflow, 'build', '    steps:\n', '    steps:\n' + step)}.items():
            with self.subTest(title=title):
                self.assertNotEqual(changed, workflow)
                self.assertIn(refused, ci_preflight.gke_admit_workflow_findings(changed))

    def test_main_hands_the_corpus_key_on_by_its_name_alone(self):
        sources = self.ci_sources()
        post, call = sources[6], ci_preflight.CORPUS_KEY_CALL
        if call not in post:
            post = in_job(post, 'corpus-parity-subset', '      mode: subset\n', '      mode: subset\n' + call)
        step = ci_preflight.CORPUS_CHECKOUT_STEP
        for job in ('corpus-parity', 'corpus-parity-subset'):
            if step not in _jobs(sources[4])[job]:
                sources[4] = in_job(sources[4], job, '    steps:\n', '    steps:\n' + step)
        sources[6] = post
        self.assertEqual(post.count(call), 1)
        self.assertEqual(sources[4].count(step), 2)
        self.assertEqual(ci_workflow_findings(*sources, others=self.other_sources()), [])
        for title, changed in {
                'all secrets': post.replace(call, '    secrets: inherit\n'),
                'one more': post.replace(
                    call, call + '      PINEFORGE_APP_PRIVATE_KEY: ${{ secrets.PINEFORGE_APP_PRIVATE_KEY }}\n')}.items():
            with self.subTest(title=title):
                sources[6] = changed
                self.assertIn('ci-post.yml job corpus-parity-subset must carry no secrets, tokens or environment',
                              ci_workflow_findings(*sources, others=self.other_sources()))

    def test_corpus_parity_rejects_readded_pull_request_trigger(self):
        sources = self.ci_sources()
        original = sources[4]
        trigger = ("  pull_request:\n"
                   "    branches: [main]\n"
                   "    paths:\n"
                   "      - 'corpus'\n")
        sources[4] = original.replace('on:\n', 'on:\n' + trigger, 1)
        self.assertNotEqual(sources[4], original)
        self.assertIn(trigger, sources[4])
        self.assertIn('corpus-parity.yml must retain exactly workflow_dispatch '
                      'and workflow_call without commented-out triggers',
                      ci_workflow_findings(*sources, others=self.other_sources()))

    def test_corpus_parity_rejects_removed_full_job_pull_request_guard(self):
        sources = self.ci_sources()
        original = sources[4]
        sources[4] = in_job(original, 'corpus-parity',
                            " && github.event_name != 'pull_request'", '')
        self.assertNotEqual(sources[4], original)
        self.assertIn('corpus-parity.yml job corpus-parity must exclude pull_request callers',
                      ci_workflow_findings(*sources, others=self.other_sources()))

    def test_corpus_parity_rejects_true_short_circuit_in_full_job_guard(self):
        sources = self.ci_sources()
        original = sources[4]
        guard = " && github.event_name != 'pull_request'"
        sources[4] = in_job(original, 'corpus-parity', guard, guard + ' || true')
        self.assertNotEqual(sources[4], original)
        self.assertIn(guard + ' || true', sources[4])
        self.assertIn('corpus-parity.yml job corpus-parity must exclude pull_request callers',
                      ci_workflow_findings(*sources, others=self.other_sources()))

    def test_corpus_parity_rejects_added_pull_request_target_trigger(self):
        sources = self.ci_sources()
        original = sources[4]
        sources[4] = original.replace('on:\n', 'on:\n  pull_request_target:\n', 1)
        self.assertNotEqual(sources[4], original)
        self.assertIn('  pull_request_target:\n', sources[4])
        self.assertIn('corpus-parity.yml must retain exactly workflow_dispatch '
                      'and workflow_call without commented-out triggers',
                      ci_workflow_findings(*sources, others=self.other_sources()))

    def test_corpus_parity_rejects_empty_pull_request_trigger(self):
        sources = self.ci_sources()
        original = sources[4]
        sources[4] = original.replace('on:\n', 'on:\n  pull_request:\n', 1)
        self.assertNotEqual(sources[4], original)
        self.assertIn('  pull_request:\n', sources[4])
        self.assertIn('corpus-parity.yml must retain exactly workflow_dispatch '
                      'and workflow_call without commented-out triggers',
                      ci_workflow_findings(*sources, others=self.other_sources()))

    def test_corpus_parity_rejects_commented_out_trigger(self):
        for event in ('pull_request', 'pull_request_target', 'push', 'schedule',
                      'workflow_dispatch', 'workflow_call'):
            with self.subTest(event=event):
                sources = self.ci_sources()
                original = sources[4]
                trigger = f'  # {event}:\n'
                sources[4] = original.replace('on:\n', 'on:\n' + trigger, 1)
                self.assertNotEqual(sources[4], original)
                self.assertIn(trigger, sources[4])
                self.assertIn('corpus-parity.yml must retain exactly workflow_dispatch '
                              'and workflow_call without commented-out triggers',
                              ci_workflow_findings(*sources, others=self.other_sources()))

    def test_corpus_parity_rejects_removed_workflow_dispatch_trigger(self):
        sources = self.ci_sources()
        original = sources[4]
        sources[4] = original.replace('  workflow_dispatch:\n', '', 1)
        self.assertNotEqual(sources[4], original)
        self.assertIn('corpus-parity.yml must retain exactly workflow_dispatch '
                      'and workflow_call without commented-out triggers',
                      ci_workflow_findings(*sources, others=self.other_sources()))

    def test_corpus_parity_rejects_added_push_trigger(self):
        sources = self.ci_sources()
        original = sources[4]
        sources[4] = original.replace('on:\n', 'on:\n  push:\n', 1)
        self.assertNotEqual(sources[4], original)
        self.assertIn('  push:\n', sources[4])
        self.assertIn('corpus-parity.yml must retain exactly workflow_dispatch '
                      'and workflow_call without commented-out triggers',
                      ci_workflow_findings(*sources, others=self.other_sources()))

    def test_corpus_parity_rejects_readded_schedule_trigger(self):
        # Every CI round fits 15 minutes: the full parity runs as the lab's parity
        # step before every merge, so the nightly schedule must not come back.
        sources = self.ci_sources()
        original = sources[4]
        self.assertNotIn('schedule', ci_preflight._events(original))
        trigger = "  schedule:\n    - cron: '30 1 * * *'\n"
        sources[4] = original.replace('on:\n', 'on:\n' + trigger, 1)
        self.assertNotEqual(sources[4], original)
        self.assertIn(trigger, sources[4])
        self.assertIn('corpus-parity.yml must retain exactly workflow_dispatch '
                      'and workflow_call without commented-out triggers',
                      ci_preflight.corpus_parity_trigger_findings(sources[4]))
        self.assertIn('corpus-parity.yml must retain exactly workflow_dispatch '
                      'and workflow_call without commented-out triggers',
                      ci_workflow_findings(*sources, others=self.other_sources()))

    def test_full_profiles_refuse_every_label_or_class_exclusion(self):
        original = self.ci_sources()
        self.assertEqual(ci_workflow_findings(*original), [])
        flag = PR_SLOW_FLAG
        # Each ci-post smoke leg runs the whole fast label: its CTest line takes no
        # label or class exclusion, however it is spelled or carried.
        for job, command in (('smoke', ' --output-junit build/ctest-junit.xml'),
                             ('smoke-arm', ' --output-junit build/ctest-junit.xml'),
                             ('sanitizers', ' --output-junit build-asan/ctest-junit.xml')):
            self.assertIn(command + '\n', _jobs(original[6])[job])
            mutations = [
                flag, flag + ' ' + flag,
                flag.replace('slow', 'slwo'),
                flag.replace('slow', 'other'),
                flag.replace("&& '--exclude-label", "&& matrix.build_type == 'Debug' && '--exclude-label"),
                flag.replace("&& '--exclude-label", "&& matrix.build_type == 'Release' && '--exclude-label"),
                "'--exclude-label slow'",
                # Keeping the text on an unrelated step does not prove that
                # the verifier itself receives the exclusion.
                f'\n      - run: echo "{flag}"',
            ]
            mutations += [flag.replace("'pull_request'", repr(event))
                          for event in ('push', 'workflow_dispatch', 'schedule', 'release')]
            for after in mutations:
                with self.subTest(job=job, after=after):
                    findings = self.mutated_file_findings(6, job, command, command + ' ' + after)
                    self.assertIn(f'{job} must keep its full population', findings)
            for after in ('--include-label fast', '--class-tier fast'):
                with self.subTest(job=job, after=after):
                    findings = self.mutated_file_findings(6, job, command, command + ' ' + after)
                    self.assertIn(f'{job} must keep its full population', findings)
        # A fast preflight or parity subset with any exclusion also fails.
        # Both admitted jobs run inline steps; inject the flag into just one
        # job and require that job's full-population refusal.
        for job in ('preflight', 'corpus-parity-subset'):
            with self.subTest(job=job):
                after = f'    steps:\n      - run: python3 scripts/ci_verify.py debug {flag}\n'
                changed = in_job(self.gke(), job, '    steps:\n', after)
                findings = self.gke_mutated_findings(job, '    steps:\n', after)
                self.assertIn(f'{job} must keep its full population', findings)
                self.assertEqual(sum('--exclude-label' in body for body in _jobs(changed).values()), 1)

    def assert_release_kernel_native_full_debug_sanitizers_exclude_slow(self, ci, release):
        jobs = _jobs(ci)
        # No ci-post leg excludes a label or a class: each smoke leg selects the whole
        # fast label, and the full profiles (with their own exclusion policy below)
        # run in the lab's verify, not in ci-post.
        self.assertTrue({'smoke', 'smoke-arm', 'sanitizers'} <= jobs.keys())
        for job, body in jobs.items():
            self.assertNotIn('--exclude-label', body)
            self.assertNotIn('--class-tier', body)
        self.assertNotIn('--exclude-label', release)
        self.assertNotIn('--class-tier', release)
        # Read the real workflow and CMake registration, rather than deriving
        # expectations from the same selector that constructs the commands.
        cmake = (ROOT / 'tests/CMakeLists.txt').read_text()
        self.assertIn('set(PINEFORGE_CI_VERIFY_SLICE_COUNT 48)', cmake)
        self.assertIn('foreach(_pf_ci_verify_slice RANGE 1 ${PINEFORGE_CI_VERIFY_SLICE_COUNT})',
                      cmake)
        row = re.search(r'add_test\(NAME test_ci_verify_slice_\$\{_pf_ci_verify_slice\}'
                        r'\s+(.*?)\)', cmake, re.DOTALL)
        self.assertIsNotNone(row)
        self.assertIn('scripts/test_ci_verify.py', row.group(1))
        self.assertIn('--slice ${_pf_ci_verify_slice}/${PINEFORGE_CI_VERIFY_SLICE_COUNT}',
                      row.group(1))
        self.assertNotIn('--class-tier', row.group(1))
        for profile in ('release', 'debug', 'kernel', 'sanitizers', 'native',
                        'live-sanitizers', 'live-tsan'):
            cfg = ci_verify.build_config([profile])
            # L6 rule 2026-10-24 02:12: the Debug builds of the full registry
            # (debug, sanitizers) exclude label slow by default; every other
            # profile, including the runner-only Debug ones, runs every row.
            default_exclusion = ['-LE', 'slow'] if profile in ('debug', 'sanitizers') else []
            self.assertEqual(ci_verify.ctest_command(cfg, cfg.build_dir, jobs=1, junit=False), [
                'ctest', '--test-dir', str(cfg.build_dir), '--output-on-failure',
                '--no-tests=error', '--parallel', '1', '--timeout', '0'] + default_exclusion)
        discovered = set(discover_test_ids(ROOT / 'scripts/test_ci_verify.py'))
        self.assertTrue(discovered)
        for event in ('push', 'workflow_dispatch', 'schedule', 'release', ''):
            for slow_answer in ('false', 'true', ''):
                with self.subTest(event=event, slow_answer=slow_answer):
                    env = {'GITHUB_EVENT_NAME': event, 'PINEFORGE_VERIFIER_SLOW': slow_answer}
                    self.assertEqual(verifier_class_tier(env), 'all')
                    self.assertEqual(set(select_test_ids(sorted(discovered),
                                                         verifier_class_tier(env))), discovered)
                    plan = {name: argv for name, argv in check_commands(ROOT, env=env, tier='slow')}
                    self.assertEqual(plan['verifier-tests'], [
                        sys.executable, str(ROOT / 'scripts/ci_run_unittest_shards.py'),
                        str(ROOT / 'scripts/test_ci_verify.py'), '--log-dir',
                        str(ROOT / 'build-ci-preflight/verifier-tests-shards')])

    def test_release_kernel_native_keep_rows_debug_sanitizers_exclude_slow_all_classes(self):
        # ci-post.yml (CI_SOURCES[6]) keeps only the smoke legs; the full-event
        # profiles run in the lab's verify (every CI round fits 15 minutes).
        ci = self.ci_sources()[6]
        release = (ROOT / '.github/workflows/release.yml').read_text()
        self.assert_release_kernel_native_full_debug_sanitizers_exclude_slow(ci, release)
        # A push path carrying an exclusion must break this coverage control.
        for job, command in (('smoke', ' --output-junit build/ctest-junit.xml'),
                             ('smoke-arm', ' --output-junit build/ctest-junit.xml'),
                             ('sanitizers', ' --output-junit build-asan/ctest-junit.xml')):
            for flag in ("${{ github.event_name == 'push' && '--exclude-label slow' || '' }}",
                         '--exclude-label slow'):
                with self.subTest(job=job, flag=flag):
                    changed = in_job(ci, job, command, command + ' ' + flag)
                    self.assertNotEqual(changed, ci)
                    with self.assertRaises(AssertionError):
                        self.assert_release_kernel_native_full_debug_sanitizers_exclude_slow(
                            changed, release)
                    sources = self.ci_sources()
                    sources[6] = changed
                    self.assertNotEqual(ci_workflow_findings(*sources), [])
        with self.assertRaises(AssertionError):
            self.assert_release_kernel_native_full_debug_sanitizers_exclude_slow(
                ci, in_job(release, 'release', '    steps:\n',
                           '    steps:\n      - run: python3 scripts/ci_verify.py release --exclude-label slow\n'))

    def test_verifier_stage_defers_slow_only_for_an_explicit_pr_answer(self):
        base = [sys.executable, str(ROOT / 'scripts/ci_run_unittest_shards.py'),
                str(ROOT / 'scripts/test_ci_verify.py'), '--log-dir',
                str(ROOT / 'build-ci-preflight/verifier-tests-shards')]
        for answer, expected in (('false', base + ['--class-tier', 'fast']),
                                 ('true', base), ('', base), ('unknown', base)):
            with self.subTest(answer=answer):
                env = {'GITHUB_EVENT_NAME': 'pull_request', 'PINEFORGE_VERIFIER_SLOW': answer}
                plan = {name: argv for name, argv in check_commands(ROOT, env=env)}
                self.assertEqual(plan['verifier-tests'], expected)
        plan = {name: argv for name, argv in check_commands(
            ROOT, env={'GITHUB_EVENT_NAME': 'pull_request'})}
        self.assertEqual(plan['verifier-tests'], base)

    def test_post_preflight_rejects_an_injected_class_filter(self):
        original, others = self.ci_sources(), self.other_sources()
        changed = original.copy()
        changed[6] = in_job(changed[6], 'preflight', PREFLIGHT_RUN,
                            PREFLIGHT_RUN + ' --class-tier fast')
        self.assertNotEqual(changed[6], original[6])
        self.assertNotEqual(ci_workflow_findings(*changed, others=others), [])

    def test_ci_contract_pins_spot_runners_time_limits_and_parallelism(self):
        original, others = self.ci_sources(), self.other_sources()
        # The pinned jobs below run on hosted images now (smoke-arm's rows name
        # HOSTED_ARM). The x86 rows keep the old size names for the job they pin, so
        # shadow them with that pin.
        GKE_2 = GKE_8 = GKE_16 = GKE_ONDEMAND_32_256 = HOSTED_X86
        GKP_2 = HOSTED_X86
        # native-live's real verifier line, read from the file below: the sized
        # ci_verify call these controls mutate (ci-post's smoke legs run no verifier).
        native_call = ('run: python3 scripts/ci_verify.py ${{ matrix.profile }} '
                       '--build-dir ${{ matrix.build_dir }}')
        native_verify = (native_call + ' --jobs ' + CORES + ' --generator Ninja '
                         + '--curl-dir "${{ steps.curl-deps.outputs.curl-dir }}" --ccache')
        native_unsized = 'native-live.yml job native-live must size its parallelism to the runner'
        self.assertIn(native_verify + '\n', _jobs(original[1])['native-live'])
        # Every unpinned PR or post job defaults to the hosted x86 image; the retired
        # self-hosted PR array is only a negative fixture (LEGACY_PR_RUNNER).
        self.assertEqual(PR_RUNNER, HOSTED_X86)
        self.assertEqual(POST_RUNNER, HOSTED_X86)
        self.assertEqual(ci_preflight.HOSTED_ARM_RUNNER, HOSTED_ARM)
        self.assertEqual(json.loads(LEGACY_PR_RUNNER), ['self-hosted', 'pf-gcp-pr'])
        self.assertEqual(MATRIX_LINUX_RUNNER, "'ubuntu-24.04'")
        self.assertEqual(MATRIX_RUNNER, '${{ fromJSON(matrix.platform.runner) }}')
        self.assertEqual(HOSTED_MATRIX_RUNNER, '${{ matrix.runner }}')
        self.assertEqual(ci_preflight.PROTECTED_RUNNER, HOSTED_X86)
        self.assertEqual(RELEASE_RUNNER, GKP_OD_4)
        self.assertEqual(PREBUILT_RUNNER, GKP_OD_PREBUILT)
        self.assertEqual(ci_preflight.PREBUILT_ARM_RUNNER, 'ubuntu-22.04-arm')
        self.assertEqual(ci_preflight.HOSTED_JOB_RUNNERS,
                         {'ci.yml': {'authz': 'ubuntu-24.04'},
                          'gke-pr.yml': {'admit': 'ubuntu-24.04', 'legs': 'ubuntu-24.04',
                                         'result': 'ubuntu-24.04',
                                         **{job: label for job, label in EXPECTED_GKE_JOBS['gke-pr.yml'].items()
                                            if job != 'build-arm'}},
                          'ci-post.yml': {'authz': HOSTED_X86, 'changes': HOSTED_X86,
                                          **EXPECTED_GKE_JOBS['ci-post.yml'],
                                          'build-gate': HOSTED_X86},
                          'corpus-parity.yml': {'authz': HOSTED_X86,
                                                 **EXPECTED_GKE_JOBS['corpus-parity.yml']},
                          'docs.yml': {'authz': 'ubuntu-24.04', 'build': 'ubuntu-24.04'},
                          'rerun-preempted.yml': {'rerun': 'ubuntu-24.04'},
                          'prebuilt-hosted-diagnostic.yml': {'observe': 'ubuntu-24.04'},
                          'macos.yml': {'build': 'macos-26'},
                          'macos-parity.yml': {'play': '${{ matrix.runner }}', 'compare': HOSTED_X86,
                                               'mac-archive': 'macos-26', 'guide': 'macos-26'},
                          'docs-post.yml': {'authz': HOSTED_X86, 'build': HOSTED_X86},
                          'native-live.yml': {'authz': HOSTED_X86,
                                              **EXPECTED_GKE_JOBS['native-live.yml'],
                                              'native-live-native': HOSTED_X86,
                                              'native-live-gate': HOSTED_X86},
                          'promote-baseline.yml': {'promote-guard': HOSTED_X86},
                          'release-ruleset-probe.yml': {'authz': HOSTED_X86}})
        self.assertEqual(ci_preflight.GKE_PR_ARM_JOB_LABELS, EXPECTED_GKE_JOBS['gke-pr.yml'])
        # The PR arm64 leg runs the fast Debug smoke (cmake and ctest at the runner's
        # core count), no ci_verify profile, so it has no sized verifier command.
        self.assertEqual(ci_preflight.GKE_PR_ARM_JOB_COMMANDS,
                         {**JOB_COMMANDS['gke-pr.yml'], 'build-arm': None})
        self.assertEqual(JOB_COMMANDS['corpus-parity.yml'], {
            'authz': None,
            'corpus-parity': ci_preflight.PARITY,
            'corpus-parity-subset': ci_preflight.PARITY,
        })
        self.assertEqual(JOB_COMMANDS['docs.yml'], {
            'authz': None, 'build': None,
        })
        self.assertEqual(ci_preflight.RELEASE_JOB_RUNNERS, {
            'release.yml': {
                'release': 'gkp-od-4cpu-8gb-amd64',
                'prebuilt': '${{ matrix.runner }}',
                'notify-hub': 'gkp-od-4cpu-8gb-amd64'},
            'release-ruleset-probe.yml': {
                'probe': HOSTED_X86},
            'promote-baseline.yml': {
                'promote': HOSTED_X86},
        })
        self.assertEqual(ci_workflow_findings(*original, others=others), [])
        mutations = (
            # Each scoped pool job must keep its canon array without a hosted fallback.
            (6, 'preflight', runner_declaration(GKE_8), runner_declaration('pf-linux-x64-16'),
             f'ci-post.yml job preflight must run on {GKE_8}'),
            (6, 'sanitizers', runner_declaration(GKE_ONDEMAND_32_256), runner_declaration('macos-26-xlarge'),
             f'ci-post.yml job sanitizers must run on {GKE_ONDEMAND_32_256}'),
            (6, 'smoke-arm', runner_declaration(HOSTED_ARM), runner_declaration('ubuntu-latest'),
             f'ci-post.yml job smoke-arm must run on {HOSTED_ARM}'),
            # Target runs-on exactly, never an earlier matrix reference or name.
            (6, 'smoke', runner_declaration(HOSTED_X86),
             '    runs-on: macos-26-large\n', f'ci-post.yml job smoke must run on {HOSTED_X86}'),
            (6, 'smoke', runner_declaration(HOSTED_X86),
             '    runs-on: ${{ matrix.larger_runner }}\n', f'ci-post.yml job smoke must run on {HOSTED_X86}'),
            (1, 'native-live', runner_declaration(NATIVE_RUNNER), runner_declaration('pf-linux-x64-16'),
             f'native-live.yml job native-live must run on {NATIVE_RUNNER}'),
            (4, 'corpus-parity', runner_declaration(GKE_16), runner_declaration('pf-linux-x64-16'),
             f'corpus-parity.yml job corpus-parity must run on {GKE_16}'),
            (4, 'corpus-parity-subset', runner_declaration(GKE_8), runner_declaration('pf-linux-x64-16'),
             f'corpus-parity.yml job corpus-parity-subset must run on {GKE_8}'),
            # An event-based paid-runner route is forbidden, even for trusted events.
            (6, 'preflight', runner_declaration(GKE_8),
             runner_declaration("${{ github.event_name == 'push' && 'pf-linux-x64-16' || 'ubuntu-24.04' }}"),
             f'ci-post.yml job preflight must run on {GKE_8}'),
            (1, 'native-live', runner_declaration(NATIVE_RUNNER),
             runner_declaration("${{ github.event_name == 'workflow_dispatch' && 'pf-linux-x64-16' || 'ubuntu-24.04' }}"),
             f'native-live.yml job native-live must run on {NATIVE_RUNNER}'),
            (4, 'corpus-parity', runner_declaration(GKE_16),
             runner_declaration("${{ github.event_name == 'schedule' && 'pf-linux-x64-16' || 'ubuntu-24.04' }}"),
             f'corpus-parity.yml job corpus-parity must run on {GKE_16}'),
            (6, 'sanitizers', runner_declaration(GKE_ONDEMAND_32_256),
             runner_declaration("${{ github.event.pull_request.head.repo.full_name == github.repository "
                                "&& 'pf-linux-x64-16' || 'ubuntu-24.04' }}"),
             f'ci-post.yml job sanitizers must run on {GKE_ONDEMAND_32_256}'),
            (6, 'corpus-parity-subset', 'uses: ./.github/workflows/corpus-parity.yml',
             'uses: someone/else/.github/workflows/corpus-parity.yml@main',
             'ci-post.yml job corpus-parity-subset calls a workflow the runner contract cannot see; '
             'call one under ./.github/workflows/'),
            # Both smoke matrices are exact: Release and Debug, no extra cell or key.
            (6, 'smoke-arm', '      matrix:\n', '      matrix:\n        os: [ubuntu-24.04-arm]\n',
             'ci-post.yml smoke-arm must select exactly Release and Debug on ubuntu-24.04-arm'),
            (6, 'smoke', '        build_type: [Release, Debug]\n',
             '        build_type: [Release, Debug]\n        include:\n'
             '          - build_type: RelWithDebInfo\n',
             'ci-post.yml smoke must select exactly Release and Debug on ubuntu-24.04'),
            (6, 'smoke', '        build_type: [Release, Debug]\n',
             '        build_type: [Release, Debug]\n        include:\n'
             '          - build_type: Release\n            larger_runner: ubuntu-24.04\n',
             'ci-post.yml must not define a larger_runner key; use the GCP fleet or hosted exceptions'),
            # Block forms of runs-on, and job ids the parser must still see.
            (5, 'build', '    runs-on: ubuntu-24.04\n',
             '    runs-on:\n      group: pineforge-ci-large\n',
             'docs.yml job build must run on ubuntu-24.04'),
            (2, 'promote', f'    runs-on: {GKP_2}\n', '    runs-on:\n      - macos-26-xlarge\n',
             f'promote-baseline.yml job promote must run on {GKP_2} (hosted)'),
            (0, None, '  authz:\n', '  extra:\n    runs-on:\n      group: pineforge-ci-large\n'
             '    steps:\n      - run: "true"\n\n  authz:\n', 'ci.yml job extra needs a pinned runner and time limit'),
            (0, None, '  authz:\n', '  extra:\n    "runs-on": pf-linux-x64-16\n'
             '    steps:\n      - run: "true"\n\n  authz:\n', 'ci.yml job extra needs a pinned runner and time limit'),
            (5, 'build', '    runs-on: ubuntu-24.04\n', '    "runs-on": pf-linux-x64-16\n',
             'docs.yml job build must run on ubuntu-24.04'),
            (5, 'build', '    runs-on: ubuntu-24.04\n', '    runs-on : macos-26-xlarge\n',
             'docs.yml job build must run on ubuntu-24.04'),
            (2, 'promote', f'    runs-on: {GKP_2}\n', "    'runs-on': macos-26-xlarge\n",
             f'promote-baseline.yml job promote must run on {GKP_2} (hosted)'),
            (5, 'build', '    runs-on: ubuntu-24.04\n', '',
             'docs.yml job build must run on ubuntu-24.04'),
            (5, None, '\njobs:\n', '\njobs:\n  pre_build:\n    runs-on: macos-26-xlarge\n    steps:\n'
             '      - run: "true"\n\n', 'docs.yml job pre_build needs a pinned runner and time limit'),
            (5, None, '\njobs:\n', '\njobs:\n  "pre-build":\n    runs-on: macos-26-xlarge\n    steps:\n'
             '      - run: "true"\n\n', 'docs.yml has jobs lines the runner contract cannot read'),
            (4, 'corpus-parity-subset', runner_declaration(GKE_8),
             '    runs-on:\n      group: pineforge-ci-large\n',
             f'corpus-parity.yml job corpus-parity-subset must run on {GKE_8}'),
            (0, 'authz', 'ubuntu-24.04', 'pf-linux-x64-16',
             'ci.yml job authz must run on ubuntu-24.04 (hosted)'),
            (5, 'build', '    runs-on: ubuntu-24.04\n', '    runs-on: pf-linux-x64-16\n',
             'docs.yml job build must run on ubuntu-24.04'),
            (2, 'promote', f'    runs-on: {GKP_2}\n', '    runs-on: macos-26-xlarge\n',
             f'promote-baseline.yml job promote must run on {GKP_2} (hosted)'),
            (0, None, '  authz:\n', '  extra:\n    runs-on: ubuntu-24.04\n    steps:\n'
             '      - run: "true"\n\n  authz:\n', 'ci.yml job extra needs a pinned runner and time limit'),
            # No job or step may declare timeout-minutes (owner #827,
            # 2026-10-20). Seed the deleted 360 line before each timeout
            # mutation: changing its value still fails; removing it passes.
            (6, 'preflight', 'timeout-minutes: 360', 'timeout-minutes: 30',
             'ci-post.yml job preflight must declare no timeout-minutes (owner #827)'),
            (6, 'smoke', 'timeout-minutes: 360', 'timeout-minutes: 45',
             'ci-post.yml job smoke must declare no timeout-minutes (owner #827)'),
            (6, 'sanitizers', 'timeout-minutes: 360', 'timeout-minutes: 60',
             'ci-post.yml job sanitizers must declare no timeout-minutes (owner #827)'),
            (6, 'smoke-arm', 'timeout-minutes: 360', 'timeout-minutes: 45',
             'ci-post.yml job smoke-arm must declare no timeout-minutes (owner #827)'),
            (6, 'build-gate', '    timeout-minutes: 360\n', '', None),
            (6, 'changes', GKE_2, 'pf-linux-x64-16',
             f'ci-post.yml job changes must run on {GKE_2}'),
            (6, 'changes', '    timeout-minutes: 360\n', '    timeout-minutes: 300\n',
             'ci-post.yml job changes must declare no timeout-minutes (owner #827)'),
            (1, 'native-live', 'timeout-minutes: 360', 'timeout-minutes: 60',
             'native-live.yml job native-live must declare no timeout-minutes (owner #827)'),
            (1, 'native-live-gate', 'timeout-minutes: 360', 'timeout-minutes: 60',
             'native-live.yml job native-live-gate must declare no timeout-minutes (owner #827)'),
            (4, 'corpus-parity', 'timeout-minutes: 360', 'timeout-minutes: 30',
             'corpus-parity.yml job corpus-parity must declare no timeout-minutes (owner #827)'),
            (4, 'corpus-parity-subset', 'timeout-minutes: 360', 'timeout-minutes: 10',
             'corpus-parity.yml job corpus-parity-subset must declare no timeout-minutes (owner #827)'),
            # A fixed count cannot follow the runner's available cores. ci-post keeps no
            # verifier profile (its smoke legs are pinned whole by their own contract), so
            # the sized-call controls read native-live's real verifier line.
            (1, 'native-live', f'--jobs {CORES}', '--jobs "$(nproc)"', native_unsized),
            (1, 'native-live', f'--jobs {CORES}', '--jobs 4', 'native-live.yml job native-live must size its parallelism to the runner'),
            (4, 'corpus-parity', f'JOBS={CORES} ./scripts', './scripts',
             'corpus-parity.yml job corpus-parity must size its parallelism to the runner'),
            (4, 'corpus-parity-subset', '          BUILD_DIR: build-corpus-parity-subset\n',
             '          BUILD_DIR: build-corpus-parity-subset\n          JOBS: "4"\n',
             'corpus-parity.yml job corpus-parity-subset must size its parallelism to the runner'),
            # ... through a multi-line run block, an = spelling, or a later flag.
            (1, 'native-live', native_call + f' --jobs {CORES}',
             'run: |\n          ' + native_call.removeprefix('run: '), native_unsized),
            (1, 'native-live', f'--jobs {CORES}', '--jobs=4', native_unsized),
            (1, 'native-live', f'--jobs {CORES} --generator Ninja',
             f'--jobs {CORES} --generator Ninja --jobs=4', native_unsized),
            (1, 'native-live', native_verify, native_verify + ' --job 4', native_unsized),
            (1, 'native-live', native_verify, native_verify + ' --jo=4', native_unsized),
            (1, 'native-live', native_verify,
             'working-directory: scripts\n        run: python3 ci_verify.py ${{ matrix.profile }} '
             '--build-dir ../${{ matrix.build_dir }} --generator Ninja '
             '--curl-dir "${{ steps.curl-deps.outputs.curl-dir }}" --ccache', native_unsized),
            (1, 'native-live', native_verify, 'run: $VERIFY', native_unsized),
            (1, 'native-live', native_verify + '\n',
             native_verify + '\n\n'
             '      - run: PYTHONPATH=scripts python3 -m ci_verify native --build-dir build-live --ccache\n',
             native_unsized),
            # A second, unsized call however it is chained, blocked or carried.
            (1, 'native-live', native_verify,
             'run: >-\n          ' + native_call.removeprefix('run: ') + f' --jobs {CORES} --ccache'
             '\n\n          python3 scripts/ci_verify.py release --build-dir build-rel --ccache',
             native_unsized),
            (1, 'native-live', native_verify + '\n',
             native_verify + '\n\n      - uses: nick-fields/retry@v3\n        with:\n'
             '          command: python3 scripts/ci_verify.py release --build-dir build-rel --ccache\n',
             native_unsized),
            (1, 'native-live', native_verify,
             native_verify + ' && python3 scripts/ci_verify.py release --build-dir build-rel --ccache',
             native_unsized),
            (1, 'native-live', native_verify,
             native_verify + '; python3 scripts/ci_verify.py release --build-dir build-rel --ccache',
             native_unsized),
            (1, 'native-live', native_verify + '\n',
             native_verify + '\n\n      - run: python3 -X dev scripts/ci_verify.py release --build-dir build-rel --ccache\n',
             native_unsized),
            (1, 'native-live', native_verify + '\n',
             native_verify + '\n\n      - run: $pythonLocation/bin/python3 scripts/ci_verify.py release '
             '--build-dir build-rel --ccache\n',
             native_unsized),
            (1, 'native-live', native_verify, native_verify + " ${{ '--jobs 4' }}", native_unsized),
            (4, 'corpus-parity-subset', f'run: JOBS={CORES} ./scripts/check_corpus_parity.sh --subset',
             f'run: JOBS={CORES} ./scripts/check_corpus_parity.sh --subset'
             ' && JOBS=4 ./scripts/check_corpus_parity.sh --subset',
             'corpus-parity.yml job corpus-parity-subset must size its parallelism to the runner'),
            (4, 'corpus-parity-subset', f'run: JOBS={CORES} ./scripts/check_corpus_parity.sh --subset',
             'run: |\n          JOBS=4 ./scripts/check_corpus_parity.sh --subset',
             'corpus-parity.yml job corpus-parity-subset must size its parallelism to the runner'),
            (4, 'corpus-parity', f'run: JOBS={CORES} ./scripts/check_corpus_parity.sh',
             'run: |\n          export JOBS=4\n          ./scripts/check_corpus_parity.sh',
             'corpus-parity.yml job corpus-parity must size its parallelism to the runner'),
            # The smoke legs keep their names: build (<image>, <type>).
            (6, 'smoke', '    name: build (ubuntu-24.04, ${{ matrix.build_type }})\n', '',
             'ci-post.yml smoke legs must keep their names: build (ubuntu-24.04, ${{ matrix.build_type }})'),
        )
        for index, job, before, after, finding in mutations:
            with self.subTest(file=CI_SOURCES[index], job=job, after=after):
                changed = original.copy()
                timeout_mutation = 'timeout-minutes:' in before
                if timeout_mutation:
                    self.assertNotIn('timeout-minutes:', _jobs(changed[index])[job])
                    changed[index] = in_job(changed[index], job, '    steps:\n',
                                            '    timeout-minutes: 360\n    steps:\n')
                    message = (f'{Path(CI_SOURCES[index]).name} job {job} '
                               'must declare no timeout-minutes (owner #827)')
                    self.assertEqual(ci_workflow_findings(*changed, others=others), [message])
                changed[index] = in_job(changed[index], job, before, after)
                findings = ci_workflow_findings(*changed, others=others)
                if timeout_mutation:
                    self.assertEqual(findings, [] if finding is None else [finding])
                else:
                    self.assertIn(finding, findings)

        # The sharded native verifier, the one remaining sharded command, pins its
        # core count on its exact line as well.
        shard_verify = (native_verify + ' --require-websocket ' + NATIVE_EXCLUSION
                        + ' --ctest-shard ${{ matrix.shard }}/4')
        with self.subTest(file=CI_SOURCES[1], job='native-live-shards', mutation='parallelism'):
            changed = original.copy()
            self.assertIn(shard_verify + '\n', _jobs(changed[1])['native-live-shards'])
            changed[1] = in_job(changed[1], 'native-live-shards', shard_verify + '\n',
                                shard_verify.replace(f'--jobs {CORES}', '--jobs 4') + '\n')
            self.assertIn('native-live.yml job native-live-shards must size its parallelism to the runner',
                          ci_workflow_findings(*changed, others=others))

    def test_verifier_looking_step_name_cannot_hide_an_unsized_call_from_mutated_file(self):
        original = self.ci_sources()
        self.assertEqual(ci_workflow_findings(*original, others=self.other_sources()), [])
        # ci-post's kernel-only leg is gone (every CI round fits 15 minutes; the kernel
        # profile runs in the lab's verify): native-live's profile job is one of the two inline
        # ci_verify calls left in a CI source (native-live-shards holds the other).
        before = ci_preflight._step_named(ci_preflight._steps(_jobs(original[1])['native-live']),
                                          '      - name: Verify (${{ matrix.profile }})')
        # Match name and run independently, preserving the intervening id/env keys.
        after = in_job(before, None, '      - name: Verify (${{ matrix.profile }})\n',
                       f'      - name: python3 scripts/ci_verify.py native --jobs {CORES}\n')
        after = in_job(after, None,
                       'run: python3 scripts/ci_verify.py ${{ matrix.profile }} '
                       '--build-dir ${{ matrix.build_dir }} ' f'--jobs {CORES} --generator Ninja',
                       'run: python3 -m ci_verify ${{ matrix.profile }} '
                       '--build-dir ${{ matrix.build_dir }} --generator Ninja')
        self.assertEqual(ci_preflight._step_values(after, 'id'), ['verify'])
        self.assertEqual(ci_preflight._step_values(after, 'env'), [
            'TMPDIR: /mnt/pineforge-native-sanitizers/${{ github.run_id }}-${{ matrix.profile }}/tmp'])
        findings = self.mutated_file_findings(1, 'native-live', before, after)
        self.assertIn('native-live.yml job native-live must size its parallelism to the runner', findings)

    def test_gcp_sites_reject_cross_class_routes(self):
        sites = list(self.gcp_sites())
        # Admitted PR 5 + post preflight/smoke/smoke-arm/sanitizers 4 + native-live 2
        # + native x86 2 + parity 2 + release 3; the dispatch canary is a separate synthetic input.
        # expectation corrected: 24 -> 21, because docs deployment, the ruleset probe and baseline
        # promotion moved to hosted pins and keep their own exact-pin controls instead of a site row
        # expectation corrected: 21 -> 18, because ci-post's preflight-slow, build, build-debug,
        # build-arm, sanitizers and kernel-only rows became the smoke, smoke-arm and sanitizers
        # smoke jobs (every CI round fits 15 minutes; the full profiles run in the lab's verify)
        self.assertEqual(len(sites), 18)
        self.assertCountEqual([(name, job) for name, job, *_ in sites],
                              [(name, job) for name, jobs in FLEET_JOB_IDS.items()
                               for job in jobs if job not in LIGHT_JOB_IDS.get(name, ())
                               and ci_preflight.RELEASE_JOB_RUNNERS.get(name, {}).get(job) != HOSTED_X86
                               and (job not in ci_preflight.HOSTED_JOB_RUNNERS.get(name, {})
                                    or job in EXPECTED_GKE_JOBS.get(name, {})
                                    or job in EXPECTED_GKP_JOBS.get(name, {}))])
        self.assertEqual(ci_preflight.runner_findings(self.workflow_sources()), [])
        for name, job, fleet, before, finding in sites:
            correct = site_runner(name, job, fleet)
            for runner in {LEGACY_PR_RUNNER, GKE_2, PR_RUNNER, POST_RUNNER, GKP_2,
                           RELEASE_RUNNER, HOSTED_ARM} - {correct}:
                with self.subTest(workflow=name, job=job, wrong_fleet=runner):
                    findings = self.routed_file_findings(name, job, before, routed_line(before, runner))
                    self.assertIn(finding, findings)

    def test_gcp_sites_pin_probe_to_the_dispatch_fleet(self):
        # The probe is a hosted release-only job now, not a protected GKE site: it has
        # its own exact-pin controls (test_probe_refuses_bad_runners and the hosted
        # credentialed-job test) instead of a gcp site row.
        sites = [site for site in self.gcp_sites() if site[0] == 'release-ruleset-probe.yml']
        self.assertEqual(sites, [])
        self.assertEqual(ci_preflight.RELEASE_JOB_RUNNERS['release-ruleset-probe.yml'],
                         {'probe': HOSTED_X86})
        self.assertEqual(ci_preflight.GKP_JOB_RUNNERS.get('release-ruleset-probe.yml'), None)

    def test_dispatch_only_job_keeps_the_post_fleet(self):
        name, job = 'dispatch-inspection.yml', 'inspect'
        # An unpinned dispatch-only job runs on the hosted x86 image: the retired
        # post-merge GKE label and any other image are refused.
        workflow = ('on: workflow_dispatch\njobs:\n  inspect:\n'
                    + runner_declaration(GKE_2)
                    + '    steps:\n      - run: git --version\n')
        self.assertIn(f'{name} job {job} may use GKE routing only at its exact pinned job and label',
                      ci_preflight.runner_findings({name: workflow}))
        hosted = in_job(workflow, job, runner_declaration(GKE_2), runner_declaration(POST_RUNNER))
        self.assertNotEqual(hosted, workflow)
        self.assertNotIn(f'{name} job {job} must run on {POST_RUNNER} for post-merge events',
                         ci_preflight.runner_findings({name: hosted}))
        changed = in_job(hosted, job, runner_declaration(POST_RUNNER),
                         runner_declaration('ubuntu-22.04'))
        self.assertNotEqual(changed, hosted)
        self.assertIn(f'{name} job {job} must run on {POST_RUNNER} for post-merge events',
                      ci_preflight.runner_findings({name: changed}))

    def test_gcp_sites_reject_retired_and_void_labels(self):
        for name, job, fleet, before, finding in self.gcp_sites():
            runner = site_runner(name, job, fleet)
            for label in ('pf-ci', 'pf-ci-x64', 'pf-ci-x64-16', 'pf-ci-release', *RETIRED_VM_LABELS,
                          'pf-gcp-engine-pr', 'pf-gcp-engine-main', 'pf-gcp-small'):
                # Refuse the wrong class alone and extra labels on a valid class.
                extra = (f'["{runner}","{label}"]'
                         if fleet in ('gke', 'gkp') else runner[:-1] + f',"{label}"]')
                for value in (f'["self-hosted","{label}"]', extra):
                    with self.subTest(workflow=name, job=job, runner=value):
                        findings = self.routed_file_findings(name, job, before, routed_line(before, value))
                        self.assertIn(finding, findings)
            for value in ('["self-hosted","pf-ci","pf-ci-x64"]',
                          '["self-hosted","pf-ci","pf-ci-x64-16"]',
                          '["self-hosted","pf-ci","pf-ci-release"]',
                          *(json.dumps(['self-hosted', json.loads(LEGACY_PR_RUNNER)[1], label])
                            for label in RETIRED_VM_LABELS)):
                with self.subTest(workflow=name, job=job, runner=value):
                    findings = self.routed_file_findings(name, job, before, routed_line(before, value))
                    self.assertIn(finding, findings)

    def test_gcp_sites_reject_hosted_fallbacks(self):
        for name, job, fleet, before, finding in self.gcp_sites():
            runner = site_runner(name, job, fleet)
            # The hosted x86 image is the exact pin of most sites now, so it is only a
            # wrong value where the pin is another image (the arm64 job, the native
            # matrix and release.yml's protected scale sets).
            for value in ('ubuntu-24.04', 'ubuntu-latest', 'ubuntu-22.04', HOSTED_ARM,
                          "${{ fromJSON('" + runner + "') || 'ubuntu-24.04' }}",
                          "${{ inputs.runner || '" + runner + "' }}"):
                if value == runner:
                    continue  # The exact pin itself is not a mutation.
                with self.subTest(workflow=name, job=job, runner=value):
                    findings = self.routed_file_findings(name, job, before, routed_line(before, value))
                    self.assertIn(finding, findings)

    def test_gcp_sites_require_the_literal_or_matrix_string_shape(self):
        for name, job, fleet, before, finding in self.gcp_sites():
            runner = site_runner(name, job, fleet)
            values = ("'" + runner + "'", json.dumps(runner))
            for value in values:
                with self.subTest(workflow=name, job=job, runner=value):
                    after = routed_line(before, value)
                    findings = self.routed_file_findings(name, job, before, after)
                    self.assertIn(finding, findings)

    def test_gcp_sites_require_every_routed_job(self):
        workflows = self.workflow_sources(legacy_release=True)
        for name, jobs in FLEET_JOB_IDS.items():
            self.assertIn(name, workflows, f'{name} required fleet workflow is missing')
            for job in jobs:
                with self.subTest(workflow=name, missing_job=job):
                    before = '  ' + job + ':' + _jobs(workflows[name])[job]
                    findings = self.routed_file_findings(name, None, before, '')
                    if (name, job) == ('gke-pr.yml', 'build-arm'):
                        # Optional job: its absence selects the OLD variant.
                        self.assertNotIn(f'{name} is missing job {job}', findings)
                    else:
                        self.assertIn(f'{name} is missing job {job}', findings)

    def test_authz_header_spacing_and_comment_are_verbatim(self):
        self.assertEqual(ci_preflight.runner_findings(self.light_workflows()), [])
        comment = '    # Fleet routing is fixed per job; credentials use protected GKE runners.\n'
        for index in (0, 1, 4, 5, 6, 7):
            name = Path(CI_SOURCES[index]).name
            runner, = ci_preflight._job_values(_jobs(self.ci_sources()[index])['authz'],
                                               'runs-on', unquote=False)
            mutations = [(f'    runs-on: {runner}\n', f'    runs-on:  {runner}\n')]
            if index == 0:
                mutations += [('          set -eu\n', '          set -ev\n'),
                              ('          set -eu\n', '          set +eu\n'),
                              ('          set -eu\n', '')]
            else:
                # The scoped headers are bound byte for byte and now carry no comment:
                # the retired fleet comment, altered copies of it and any other comment
                # line inserted into the header are all refused.
                header_name = '    name: authz\n'
                mutations += [(header_name, header_name + comment),
                              (header_name, header_name + comment.replace('fixed', 'dynamic')),
                              (header_name, header_name + comment.replace('credentials', 'jobs')),
                              (header_name, header_name + '    # A different header comment.\n')]
            for before, after in mutations:
                with self.subTest(workflow=name, replacement=after):
                    findings = self.mutated_file_findings(index, 'authz', before, after)
                    self.assertEqual(findings, [f'{name} must start with the verbatim canon authz job'])

    def test_corpus_routes_reject_the_legacy_conditional(self):
        legacy = '''>-
      ${{ github.event_name != 'pull_request_target' &&
          github.actor != 'dependabot[bot]' && github.triggering_actor != 'dependabot[bot]' &&
          contains(fromJSON('["push","pull_request","workflow_dispatch","schedule","release"]'), github.event_name) &&
          (github.event_name != 'pull_request' ||
           (github.event.pull_request.head.repo.full_name == github.repository && github.event.pull_request.head.repo.fork == false)) &&
          fromJSON('["self-hosted","pf-ci","pf-ci-x64-16"]') || 'ubuntu-24.04' }}'''
        # The whole expression and variations of its former event/bot/fork
        # guards are all invalid now: each corpus route must be a literal.
        replacements = (
            legacy,
            legacy.replace('["self-hosted","pf-ci","pf-ci-x64-16"]', PR_RUNNER),
            legacy.replace("          github.actor != 'dependabot[bot]' && "
                           "github.triggering_actor != 'dependabot[bot]' &&\n", ''),
            legacy.replace("github.actor != 'dependabot[bot]' && ", ''),
            legacy.replace(" && github.triggering_actor != 'dependabot[bot]'", ''),
            legacy.replace("'ubuntu-24.04'", "'ubuntu-latest'"),
            legacy.replace(' && github.event.pull_request.head.repo.fork == false', ''),
            legacy.replace("github.event_name != 'pull_request_target' &&", 'true &&'),
            legacy.replace('"schedule","release"', '"schedule","release","workflow_run"'),
        )
        for job in ('corpus-parity', 'corpus-parity-subset'):
            for value in replacements:
                with self.subTest(job=job, expression=value):
                    expected = EXPECTED_GKE_JOBS['corpus-parity.yml'][job]
                    before = runner_declaration(expected)
                    findings = self.routed_file_findings('corpus-parity.yml', job, before,
                                                         routed_line(before, value))
                    self.assertIn(f'corpus-parity.yml job {job} must run on {expected}', findings)

    def test_legacy_metadata_cannot_replace_runner_pins(self):
        workflows = self.workflow_sources()
        # Metadata is never a scheduler input, on either event class.
        sites = [site for site in self.gcp_sites()
                 if 'PF_CI_LABELS:' in _jobs(workflows[site[0]])[site[1]]]
        # Post preflight 1 + post parity 2; admitted jobs have no legacy metadata.
        self.assertEqual(len(sites), 3)
        self.assertCountEqual([(name, job) for name, job, *_ in sites], [
            ('ci-post.yml', 'preflight'),
            ('corpus-parity.yml', 'corpus-parity'),
            ('corpus-parity.yml', 'corpus-parity-subset'),
        ])
        for name, job, _, before, finding in sites:
            env = ci_preflight._job_block(_jobs(workflows[name])[job], 'env')
            markers = [line + '\n' for line in env if ci_preflight._key_value(line, 'PF_CI_LABELS') is not None]
            self.assertEqual(len(markers), 1)
            # These old declarations are not scheduler inputs. Removing or
            # updating one cannot excuse a wrong literal or matrix runner.
            for replacement in ('', f"      PF_CI_LABELS: '{PR_RUNNER}'\n",
                                f"      PF_CI_LABELS: '{GKP_2}'\n",
                                f"      PF_CI_LABELS: '{RELEASE_RUNNER}'\n"):
                with self.subTest(workflow=name, job=job, metadata=replacement):
                    changed = in_job(workflows[name], job, markers[0], replacement)
                    self.assertEqual(ci_preflight.runner_findings(dict(workflows, **{name: changed})), [])
                    for runner in (GKP_2, RELEASE_RUNNER):
                        routed = in_job(changed, job, before, routed_line(before, runner))
                        findings = ci_preflight.runner_findings(dict(workflows, **{name: routed}))
                        self.assertIn(finding, findings)
        # A step-level declaration also cannot stand in for the actual runner.
        before = runner_declaration(HOSTED_X86)
        for job in ('preflight', 'corpus-parity-subset'):
            with self.subTest(inline_job=job):
                changed = in_job(workflows['gke-pr.yml'], job, before,
                                 routed_line(before, GKP_2))
                changed = in_job(changed, job, '      - name: Checkout the admitted head\n',
                                 '      - name: Checkout the admitted head\n        env:\n'
                                 f"          PF_CI_LABELS: '{LEGACY_PR_RUNNER}'\n")
                findings = ci_preflight.runner_findings(dict(workflows, **{'gke-pr.yml': changed}))
                self.assertIn(f'gke-pr.yml job {job} must run on {HOSTED_X86}', findings)

    def test_ci_contract_pins_the_docs_only_skip(self):
        """Keep each pipeline's path policy and dependencies; PR suite jobs
        also require a ready PR, and post-merge preflight always runs."""
        original, others = self.ci_sources(), self.other_sources()
        self.assertEqual(ci_workflow_findings(*original, others=others), [])
        docs_skip = f'    if: {DOCS_ONLY_SKIP}\n'
        mutations = []
        for index, proofs, policy in ((6, PROOF_JOBS, DOCS_ONLY_SKIP),):
            wrong_skips = [f'    if: {ready_pr(condition) if index == 0 else condition}\n'
                           for condition in (
                               "${{ needs.changes.outputs.docs_only != 'true' }}",
                               "${{ !cancelled() && needs.changes.outputs.docs_only == 'false' }}",
                               "${{ !cancelled() && needs.changes.outputs.docs_only != 'true' }}",
                           )]
            for job in proofs:
                skip = f'    if: {policy}\n'
                refused = f'{job} must start alongside preflight, after authz and changes'
                mutations += [
                    (index, job, '    needs: [authz, changes]\n', '', refused),
                    (index, job, '    needs: [authz, changes]\n', '    needs: [changes, preflight]\n', refused),
                    (index, job, '    needs: [authz, changes]\n', '    needs: preflight\n', refused),
                    (index, job, skip, '', refused),
                    (index, job, skip, wrong_skips[0], refused),
                    (index, job, skip, wrong_skips[1], refused),
                    (index, job, skip, skip.replace("!= 'true'", "!= 'true' && github.event_name != 'push'"),
                     refused),
                    (index, job, skip, wrong_skips[2], refused)]
        mutations += [
            (6, 'preflight', '    needs: [authz, changes]\n', '',
             'preflight must follow authz and changes'),
            (6, 'preflight', '    needs: [authz, changes]\n', '    needs: build\n',
             'preflight must follow authz and changes'),
            (6, 'preflight', f'    if: {AUTHZ_ALWAYS}\n', docs_skip,
             'preflight must follow authz and changes'),
            (6, 'preflight', f'    if: {AUTHZ_ALWAYS}\n', '',
             'preflight must follow authz and changes'),
            (6, 'changes', '    steps:\n', '    needs: preflight\n    steps:\n',
             'changes must start after authz'),
            (6, 'changes', '    steps:\n',
             "    if: github.event_name != 'pull_request'\n    steps:\n",
             'changes must start after authz'),
            # A job that continues on error reports success however it ended.
            (6, 'sanitizers', '    steps:\n', '    continue-on-error: true\n    steps:\n',
             'ci-post.yml job sanitizers must not continue on error'),
            (6, 'build-gate', '        shell: bash\n', '        shell: bash\n        continue-on-error: true\n',
             'ci-post.yml job build-gate must not continue on error'),
            (6, 'preflight', f'        run: {PREFLIGHT_RUN}\n',
             f'        run: {PREFLIGHT_RUN}\n'
             '        continue-on-error: true\n', 'ci-post.yml job preflight must not continue on error')]
        for index, job, before, after, finding in mutations:
            with self.subTest(job=job, after=after):
                changed = original.copy()
                changed[index] = in_job(changed[index], job, before, after)
                self.assertNotEqual(changed[index], original[index])
                findings = ci_workflow_findings(*changed, others=others)
                self.assertTrue(any(finding in line for line in findings), findings)
        # The same wiring spelled another way is no finding.
        for index, job, before, after in (
                (6, 'smoke', '    needs: [authz, changes]\n', '    needs: [changes, authz]\n'),
                (6, 'sanitizers', f'    if: {HEAVY_SKIP}\n', f'    if: "{HEAVY_SKIP}"\n'),
                (6, 'changes', '    steps:\n', '    # classify first\n    steps:\n')):
            with self.subTest(job=job, harmless=after):
                changed = original.copy()
                changed[index] = in_job(changed[index], job, before, after)
                self.assertEqual(ci_workflow_findings(*changed, others=others), [])
        for job in ('preflight', 'build', 'build-debug', 'build-arm', 'corpus-parity-subset'):
            body = _jobs(self.gke())[job]
            condition, = ci_preflight._job_values(body, 'if')
            for before, after in (
                    ('    needs: [admit]\n', ''),
                    ('    needs: [admit]\n', '    needs: preflight\n'),
                    ('    needs: [admit]\n', '    needs: [admit, preflight]\n'),
                    (f'    if: {condition}\n', ''),
                    (f'    if: {condition}\n', '    if: always()\n'),
                    (f'    if: {condition}\n', f'    if: {DOCS_ONLY_SKIP}\n')):
                with self.subTest(job=job, after=after):
                    self.assertIn(f'gke-pr.yml {job} must follow admission and keep its path policy',
                                  self.gke_mutated_findings(job, before, after))
        for job in ('admit', 'preflight', 'legs', 'result'):
            self.assertIn(f'gke-pr.yml job {job} must not continue on error',
                          self.gke_mutated_findings(
                              job, '    steps:\n', '    continue-on-error: true\n    steps:\n'))

    def test_build_gate_rejects_missing_matrix_exceptions_on_push(self):
        original, others = self.ci_sources(), self.other_sources()
        self.assertEqual(ci_workflow_findings(*original, others=others), [])
        passed = ('          passed() { [[ "$1" == "success" || '
                  '( "$docs_only" == "true" && "$1" == "skipped" ) ]]; }\n')
        mutations = (
            # The whole step is pinned, name included; the previous name fails the exact gate pin.
            ('      - name: Require every verification job to have passed\n',
             '      - name: Require every verification lane to have passed\n'),
            # (e) Neither an empty result nor a skipped smoke matrix on push is the
            # PR's absent cell; accepting either must fail the exact gate pin.
            (passed, passed.replace('|| (', '|| -z "$1" || (')),
            (passed, passed.replace('|| (', '|| "$1" == "skipped" || (')),
            ('passed "$SMOKE_RESULT"',
             '( passed "$SMOKE_RESULT" || [[ "$GITHUB_EVENT_NAME" == "push" ]] )'),
            ('passed "$ARM_SMOKE_RESULT"',
             '( passed "$ARM_SMOKE_RESULT" || [[ "$GITHUB_EVENT_NAME" == "push" ]] )'),
            ('          SMOKE_RESULT: ${{ needs.smoke.result }}\n',
             "          SMOKE_RESULT: ${{ needs.smoke.result || 'success' }}\n"),
            ('          docs_only=false\n', '          docs_only=true\n'),
            ('            && passed "$SANITIZER_RESULT" && passed "$PARITY_RESULT"\n',
             '            && passed "$SANITIZER_RESULT" && passed "$PARITY_RESULT"\n'
             '          true\n'),
        )
        for before, after in mutations:
            with self.subTest(after=after):
                changed = original.copy()
                changed[6] = in_job(changed[6], 'build-gate', before, after)
                self.assertNotEqual(changed[6], original[6])
                self.assertIn(
                    'build-gate must keep the exact result policy: success or a classified docs-only skip',
                    ci_workflow_findings(*changed, others=others))

    def test_build_aggregate_requires_matrix_success_on_pr_and_full_events(self):
        env = {'PATH': os.environ.get('PATH', '/usr/bin:/bin'),
               'AUTHZ_RESULT': 'success',
               'CHANGES_RESULT': 'success', 'DOCS_ONLY': 'false',
               'PREFLIGHT_RESULT': 'success',
               'X86_GCC133_RESULT': 'success',
               **{variable: 'success' for variable in PROOF_JOBS.values()}}
        pr_script = job_script(self.gke(), 'legs', 'Require every proof leg')
        for variable in PR_ARM_PROOF_JOBS.values():
            for outcome in ('success', 'failure', 'cancelled', 'skipped', ''):
                env_pr = {**dict.fromkeys(PR_ARM_PROOF_JOBS.values(), 'success'), 'ARM_RELEVANT': 'true'}
                env_pr['X86_RESULT'] = 'success'
                result = subprocess.run(
                    ['bash', '--noprofile', '--norc', '-eo', 'pipefail', '-c', pr_script],
                    env={'PATH': env['PATH'], **env_pr, variable: outcome},
                    capture_output=True, text=True)
                self.assertEqual(result.returncode, 0 if outcome == 'success' else 1,
                                 result.stdout + result.stderr)
        for event in ('push', 'workflow_dispatch', 'schedule', 'release'):
            script = job_script(self.ci_sources()[6], 'build-gate',
                                'Require every verification job to have passed')
            matrices = [('X86_GCC133_RESULT', 'native x86 GNU 13.3.0')]
            matrices.append(('SMOKE_RESULT', 'amd64 smoke'))
            if event != 'pull_request':
                matrices.append(('ARM_SMOKE_RESULT', 'arm64 smoke'))
            for variable, label in matrices:
                for outcome in ('success', 'failure', 'cancelled', 'skipped', ''):
                    with self.subTest(event=event, job=variable, matrix=outcome):
                        result = subprocess.run(
                            ['bash', '--noprofile', '--norc', '-eo', 'pipefail', '-c', script],
                            env={**env, 'GITHUB_EVENT_NAME': event, variable: outcome},
                            capture_output=True, text=True)
                        self.assertEqual(result.returncode, 0 if outcome == 'success' else 1,
                                         result.stdout + result.stderr)
                        self.assertIn(f'{label}: {outcome}\n', result.stdout)

    def test_the_build_aggregate_passes_a_docs_only_skip_and_nothing_else(self):
        """Run the aggregate's own shell over every outcome of every job: a
        proof job passes by succeeding, or by being skipped after changes
        succeeded and answered docs-only; preflight always has to succeed."""
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        script = Path(directory.name) / 'gate.sh'
        script.write_text(job_script(self.ci_sources()[6], 'build-gate',
                                     'Require every verification job to have passed'))
        env = {'PATH': os.environ.get('PATH', '/usr/bin:/bin'), 'AUTHZ_RESULT': 'success',
               'GITHUB_EVENT_NAME': 'push'}
        jobs = list(PROOF_JOBS.values())
        vectors = set()
        for common in ('success', 'skipped'):
            for odd in range(len(jobs)):
                for outcome in ('success', 'skipped', 'failure', 'cancelled'):
                    results = [common] * len(jobs)
                    results[odd] = outcome
                    vectors.add(tuple(results))
        cases = [(changes, docs_only, preflight, *results, 'success')
                 for preflight in ('success', 'failure', 'skipped', 'cancelled')
                 for changes in ('success', 'failure', 'skipped')
                 for docs_only in ('true', 'false', '') for results in sorted(vectors)]
        # One bash reads every case; each runs the step in a subshell with the
        # options GitHub gives a bash step (-e, pipefail).
        names = ['CHANGES_RESULT', 'DOCS_ONLY', 'PREFLIGHT_RESULT', *jobs,
                 'X86_GCC133_RESULT']
        # The harness's own variables share no name with the step's.
        columns = [f'case_{name.lower()}' for name in names]
        driver = ('while read -r ' + ' '.join(columns) + '; do\n'
                  '  [ "$case_docs_only" = - ] && case_docs_only=\n'
                  '  ( set -eo pipefail\n'
                  '    export ' + ' '.join(f'{name}="${column}"' for name, column in zip(names, columns))
                  + '\n'
                  '    unset ' + ' '.join(columns) + '\n'
                  '    . "$1" ) >/dev/null 2>&1\n'
                  '  echo "$?"\n'
                  'done\n')
        answers = subprocess.run(
            ['bash', '--noprofile', '--norc', '-c', driver, 'gate', str(script)], env=env,
            input=''.join(' '.join(value or '-' for value in case) + '\n' for case in cases),
            capture_output=True, text=True, check=True).stdout.split()
        self.assertEqual(len(answers), len(cases))
        for case, answer in zip(cases, answers):
            changes, docs_only, preflight, *results = case
            excused = changes == 'success' and docs_only == 'true'
            expected = changes == 'success' and preflight == 'success' and all(
                result == 'success' or (excused and result == 'skipped') for result in results)
            with self.subTest(case=dict(zip(names, case))):
                self.assertEqual(answer == '0', expected, answer)
        # And as the runner starts it: the docs-only pass, and a skip that is not.
        docs_only = dict(zip(names, ('success', 'true', 'success', *['skipped'] * len(jobs),
                                     'success')))
        for override, code in (({}, 0), ({'DOCS_ONLY': 'false'}, 1), ({'CHANGES_RESULT': 'failure'}, 1),
                               *[({'AUTHZ_RESULT': result}, 1)
                                 for result in ('failure', 'cancelled', 'skipped', '')]):
            with self.subTest(override=override):
                result = subprocess.run(['bash', '--noprofile', '--norc', '-eo', 'pipefail', str(script)],
                                        env={**env, **docs_only, **override}, capture_output=True, text=True)
                self.assertEqual(result.returncode, code, result.stdout + result.stderr)
                self.assertIn('preflight: success', result.stdout)
                self.assertIn('amd64 smoke: skipped', result.stdout)
                self.assertIn('arm64 smoke: skipped', result.stdout)
        # Native x86 must succeed on every event, a passing docs-only push included:
        # every other leg is set as in that passing run, so only this result decides.
        for outcome in ('failure', 'cancelled', 'skipped', ''):
            with self.subTest(native_x86=outcome):
                result = subprocess.run(
                    ['bash', '--noprofile', '--norc', '-eo', 'pipefail', str(script)],
                    env={**env, **docs_only, 'X86_GCC133_RESULT': outcome},
                    capture_output=True, text=True)
                self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertIn(f'native x86 GNU 13.3.0: {outcome}\n', result.stdout)

    def github_only_aggregate(self, rows, *, files_response='fixture',
                              second_rows=None, results=None):
        """Run both compare readers, the real classifier, veto and result.

        Only gh API transport is replaced; classifier subprocesses and workflow
        scripts execute unchanged. A reader failure stops the remaining work.
        """
        announce_compare_fixture_paths(ROOT / '.github/workflows/gke-pr.yml')
        ci = self.gke()
        readers = (
            job_script(ci, 'admit', 'Read the payload-bound compare file list'),
            job_script(ci, 'result', 'Re-read the payload-bound compare list'),
        )
        veto = job_script(ci, 'result', 'Apply the one-way code-extension veto')
        gate = job_script(ci, 'result', 'Require an independently consistent successful result')
        endpoint = 'repos/pfrel/pineforge-engine/compare/' + 'b' * 40 + '...' + 'a' * 40
        driver = r'''
import json
from pathlib import Path
import re
import subprocess
import sys
from unittest import mock

fixture = json.loads(Path(sys.argv[1]).read_text())
requests = []
run = subprocess.run

def transport(argv, **kwargs):
    if argv[:2] != ["gh", "api"]:
        return run(argv, **kwargs)
    url = argv[2]
    requests.append(url)
    assert (url == fixture["endpoint"]
            or re.fullmatch(re.escape(fixture["endpoint"]) + r"\?per_page=100&page=[1-9]\d*",
                            url)), "compare binding mismatch"
    if fixture["files_response"] is None:
        raise subprocess.CalledProcessError(1, argv, stderr="compare API unavailable")
    text = (json.dumps({"files": fixture["rows"] if len(requests) == 1 else None})
            if fixture["files_response"] == "fixture" else fixture["files_response"])
    return subprocess.CompletedProcess(argv, 0, text, "")

try:
    with mock.patch("subprocess.run", side_effect=transport):
        exec(compile(Path(sys.argv[2]).read_text(), "gke-pr compare step", "exec"), {})
finally:
    Path(sys.argv[3]).write_text(json.dumps(requests))
'''
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            env = {'PATH': os.environ.get('PATH', '/usr/bin:/bin'),
                   'REPO': 'pfrel/pineforge-engine', 'BASE_SHA': 'b' * 40, 'HEAD_SHA': 'a' * 40,
                   'PATH_FILE': str(root / 'paths'), 'GH_TOKEN': 'fixture-token',
                   'ADMIT_RESULT': 'success', 'ALLOWED': 'true',
                   'PREFLIGHT_RESULT': 'success', 'X86_RESULT': 'success',
                   'LEGS_RESULT': 'skipped',
                   **(results or {})}
            requests = []
            for index, reader in enumerate(readers):
                output = root / f'class-{index}'
                env['GITHUB_OUTPUT'] = str(output)
                announce_compare_fixture_paths(
                    root / 'transport.json', root / 'reader.py', root / 'requests.json',
                    root / 'paths', output, ROOT / 'scripts/ci_docs_only.py', sys.executable)
                (root / 'reader.py').write_text(reader)
                (root / 'transport.json').write_text(json.dumps({
                    'endpoint': endpoint,
                    'rows': second_rows if index and second_rows is not None else rows,
                    'files_response': files_response}))
                read_result = subprocess.run(
                    [sys.executable, '-c', driver, str(root / 'transport.json'),
                     str(root / 'reader.py'), str(root / 'requests.json')],
                    cwd=ROOT, env=env, capture_output=True, text=True)
                requests += json.loads((root / 'requests.json').read_text())
                self.assertNotIn('AssertionError', read_result.stderr, read_result.stderr)
                if read_result.returncode:
                    self.assertFalse(output.exists(), 'a failed reader must never publish a skip')
                    return read_result, requests
                if not index:
                    classified = subprocess.run(
                        [sys.executable, str(ROOT / 'scripts/ci_docs_only.py'),
                         '--paths', env['PATH_FILE'], '--github-output', str(output)],
                        cwd=ROOT, env=env, capture_output=True, text=True)
                    if classified.returncode:
                        return classified, requests
                values = dict(line.split('=', 1) for line in output.read_text().splitlines())
                env[('SECOND' if index else 'ADMIT') + '_DOCS_ONLY'] = values['docs_only']
                env[('SECOND' if index else 'ADMIT') + '_GITHUB_ONLY'] = values['github_only']
                env[('SECOND' if index else 'ADMIT') + '_ARM_RELEVANT'] = values['arm_relevant']
            env['GITHUB_OUTPUT'] = str(root / 'veto-output')
            announce_compare_fixture_paths(root / 'paths', root / 'veto-output', sys.executable)
            checked = subprocess.run([sys.executable, '-c', veto], env=env,
                                     capture_output=True, text=True)
            if checked.returncode:
                return checked, requests
            env['CODE_EXTENSION'] = (root / 'veto-output').read_text().strip().split('=', 1)[1]
            result = subprocess.run(['bash', '--noprofile', '--norc', '-eo', 'pipefail', '-c', gate],
                                    env=env, capture_output=True, text=True)
            return result, requests

    def test_github_only_aggregate_src_skip_fails(self):
        original = [{'filename': '.github/workflows/ci.yml', 'status': 'modified'}]
        changed = [dict(original[0], filename='src/c_abi.cpp')]
        self.assertNotEqual(changed, original, 'the mutation must change the API diff input')
        baseline, _ = self.github_only_aggregate(original)
        self.assertEqual(baseline.returncode, 0, baseline.stdout + baseline.stderr)
        result, requests = self.github_only_aggregate(changed)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertTrue(any('/compare/' in url for url in requests))
        self.assertIn('proof legs did not pass', result.stdout)

    def test_github_only_aggregate_workflow_skip_passes(self):
        original = [{'filename': 'src/c_abi.cpp', 'status': 'modified'}]
        changed = [dict(original[0], filename='.github/workflows/ci.yml')]
        self.assertNotEqual(changed, original, 'the mutation must change the API diff input')
        baseline, _ = self.github_only_aggregate(original)
        self.assertNotEqual(baseline.returncode, 0, baseline.stdout + baseline.stderr)
        result, _ = self.github_only_aggregate(changed)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        # The path exception excuses only skipped PR proofs, never a failed or
        # cancelled PR proof, or an unsuccessful authz/classification/preflight.
        # Full-event jobs are absent from this workflow (PR_PROOF_JOBS).
        baseline_results = {'ADMIT_RESULT': 'success', 'ALLOWED': 'true',
                            'PREFLIGHT_RESULT': 'success', 'LEGS_RESULT': 'skipped'}
        for variable in baseline_results:
            for outcome in ('failure', 'cancelled', ''):
                with self.subTest(lane=variable, result=outcome):
                    mutated = {**baseline_results, variable: outcome}
                    self.assertNotEqual(mutated, baseline_results, 'the mutation must change a lane result')
                    failed, _ = self.github_only_aggregate(changed, results=mutated)
                    self.assertNotEqual(failed.returncode, 0, failed.stdout + failed.stderr)
        for event in ('push', 'schedule', 'workflow_dispatch'):
            self.assertIn('gke-pr.yml: trigger must be exactly pull_request_target',
                          self.gke_mutated_findings(None, '  pull_request_target:\n',
                                                     f'  {event}:\n'))

    def test_github_only_aggregate_defers_only_full_event_lanes(self):
        # Pin the admitted PR proofs independently of the post-only set.
        self.assertEqual(PR_PROOF_JOBS,
                         {'build': 'BUILD_RESULT', 'build-debug': 'DEBUG_RESULT',
                          'corpus-parity-subset': 'PARITY_RESULT'})
        self.assertEqual(PR_ARM_PROOF_JOBS,
                         {'build': 'BUILD_RESULT', 'build-debug': 'DEBUG_RESULT',
                          'build-arm': 'ARM_RESULT',
                          'corpus-parity-subset': 'PARITY_RESULT'})
        # Every CI round fits 15 minutes: ci-post's own legs are the amd64 and arm64
        # smoke matrices and the sanitizer smoke (preflight-slow, the leg aggregates,
        # kernel-only, native-live and the full parity call left ci-post for the
        # lab's verify and parity steps).
        deferred = {job: variable for job, variable in PROOF_JOBS.items()
                    if job not in PR_ARM_PROOF_JOBS}
        self.assertEqual(deferred, {
            'smoke': 'SMOKE_RESULT', 'smoke-arm': 'ARM_SMOKE_RESULT',
            'sanitizers': 'SANITIZER_RESULT'})
        sources = self.ci_sources()
        pr_jobs, post_jobs = _jobs(self.gke()), _jobs(sources[6])
        pr_gate, post_gate = pr_jobs['legs'], post_jobs['build-gate']
        self.assertEqual(set(ci_preflight._needs(pr_gate)),
                         {'admit', NATIVE_X86_JOB, *PR_ARM_PROOF_JOBS})
        self.assertEqual(ci_preflight._needs(pr_jobs['result']),
                         ['admit', 'preflight', NATIVE_X86_JOB, 'legs'])
        self.assertIn('ARM_RESULT: ${{ needs.build-arm.result }}', pr_gate)
        self.assertIn('ARM_SMOKE_RESULT: ${{ needs.smoke-arm.result }}', post_gate)
        rows = [{'filename': '.github/workflows/ci.yml', 'status': 'modified'}]
        for job, variable in deferred.items():
            with self.subTest(job=job):
                self.assertNotIn(job, pr_jobs)
                self.assertNotIn(variable, pr_gate)
                self.assertIn(job, ci_preflight._needs(post_gate))
                self.assertIn(f'{variable}: ${{{{ needs.{job}.result }}}}', post_gate)
            for outcome in ('failure', 'cancelled', ''):
                with self.subTest(job=job, result=outcome):
                    result, _ = self.github_only_aggregate(rows, results={variable: outcome})
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_github_only_aggregate_mixed_ci_script_skip_fails(self):
        original = [{'filename': '.github/workflows/ci.yml', 'status': 'modified'}]
        baseline, _ = self.github_only_aggregate(original)
        self.assertEqual(baseline.returncode, 0, baseline.stdout + baseline.stderr)
        for filename in ('scripts/ci_preflight.py', 'scripts/ci_verify.py', 'scripts/ci_docs_only.py'):
            with self.subTest(filename=filename):
                changed = original + [{'filename': filename, 'status': 'modified'}]
                self.assertNotEqual(changed, original, 'the mutation must change the API diff input')
                result, _ = self.github_only_aggregate(changed)
                self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertIn('proof legs did not pass', result.stdout)

    def test_github_only_aggregate_empty_or_unreadable_diff_fails_closed(self):
        original = [{'filename': '.github/workflows/ci.yml', 'status': 'modified'}]
        all_success = {'LEGS_RESULT': 'success'}
        baseline, _ = self.github_only_aggregate(original)
        self.assertEqual(baseline.returncode, 0, baseline.stdout + baseline.stderr)
        # Exercise empty, missing paths, malformed paths, and missing rename
        # origins through the real reader rather than a precomputed boolean.
        for changed in ([], [{}], [{'filename': '', 'status': 'modified'}],
                        [{'filename': '.github/../src/c_abi.cpp', 'status': 'modified'}],
                        [{'filename': '.github/workflows/ci.yml', 'status': 'renamed'}]):
            with self.subTest(rows=changed):
                self.assertNotEqual(changed, original, 'the mutation must change the API diff input')
                result, _ = self.github_only_aggregate(changed, results=all_success)
                self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertEqual(result.stdout, '', 'the result shell must not run after reader failure')
        for response in ('', '{', '{}', '[]', None):
            with self.subTest(response=response):
                self.assertNotEqual(response, json.dumps(original),
                                    'the mutation must change the API response bytes')
                result, _ = self.github_only_aggregate(original, files_response=response,
                                                     results=all_success)
                self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertEqual(result.stdout, '')
        for response in ('{"files": null}', '{"files": {}}', '{"files": [null]}'):
            with self.subTest(response=response):
                result, _ = self.github_only_aggregate(original, files_response=response,
                                                     results=all_success)
                self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertEqual(result.stdout, '')

    def test_github_only_diff_reads_complete_compare_and_both_rename_paths(self):
        original = [{'filename': f'.github/workflows/check-{index}.yml', 'status': 'modified'}
                    for index in range(205)]
        endpoint = 'repos/pfrel/pineforge-engine/compare/' + 'b' * 40 + '...' + 'a' * 40
        baseline, requests = self.github_only_aggregate(original)
        self.assertEqual(baseline.returncode, 0, baseline.stdout + baseline.stderr)
        self.assertEqual(requests, [endpoint, endpoint])
        changed = original[:-1] + [dict(original[-1], filename='scripts/ci_preflight.py')]
        self.assertNotEqual(changed, original, 'the mutation must change the last compare row')
        result, requests = self.github_only_aggregate(changed)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(requests, [endpoint, endpoint])
        rename = [{'filename': '.github/workflows/new.yml', 'status': 'renamed',
                   'previous_filename': '.github/workflows/old.yml'}]
        baseline, _ = self.github_only_aggregate(rename)
        self.assertEqual(baseline.returncode, 0, baseline.stdout + baseline.stderr)
        for key in ('filename', 'previous_filename'):
            changed = [dict(rename[0], **{key: 'scripts/ci_preflight.py'})]
            self.assertNotEqual(changed, rename, 'the mutation must change a rename side')
            result, _ = self.github_only_aggregate(changed)
            self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        for changed in ([{'filename': 'src/c_abi.cpp'}], [{'filename': 'docs/ci.md'}]):
            result, requests = self.github_only_aggregate(rename, second_rows=changed)
            self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertTrue(all('/compare/' + 'b' * 40 + '...' + 'a' * 40 in url
                                for url in requests))
            self.assertIn('classification changed', result.stdout)
        for before in ('test "$live_head" = "$HEAD_SHA"', 'test "$live_base" = main',
                       'test "$state" = open'):
            self.assertIn('gke-pr.yml admit must refuse drafts and stale or unauthorized identities',
                          self.gke_mutated_findings('admit', before, 'true'))

    def test_arm_relevance_is_recomputed_from_compare_files(self):
        # Both old class flags stay false; only the independent arm answer
        # changes when the second compare contains an unknown path.
        rows = [{'filename': 'docs/ci.md', 'status': 'modified'},
                {'filename': '.github/workflows/ci.yml', 'status': 'modified'}]
        result, _ = self.github_only_aggregate(rows, results={'LEGS_RESULT': 'success'})
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        changed = rows + [{'filename': 'weird/blob.bin', 'status': 'modified'}]
        result, _ = self.github_only_aggregate(
            rows, second_rows=changed, results={'LEGS_RESULT': 'success'})
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('arm relevance classification changed', result.stdout)

    def test_github_only_contract_refuses_previous_job_trust_and_reader_bypasses(self):
        original = self.gke()
        self.assertEqual(ci_workflow_findings(*self.ci_sources(), others=self.other_sources()), [])
        reader = ci_preflight._step_named(ci_preflight._steps(_jobs(original)['result']),
                                           '        id: second-classify')
        for job, marker in (('admit', '      - name: Read the payload-bound compare file list'),
                            ('result', '        id: second-classify')):
            step = ci_preflight._step_named(ci_preflight._steps(_jobs(original)[job]), marker)
            env = '\n'.join(ci_preflight._step_block(step, 'env')[1:])
            self.assertEqual(ci_preflight._job_values(env, 'GH_TOKEN'), ['${{ github.token }}'])
            self.assertEqual(ci_preflight._job_values(env, 'REPO'), ['${{ github.repository }}'])
        for job, before, after, finding in (
                ('result', 'steps.second-classify.outputs.github_only', 'needs.admit.outputs.github_only',
                 'gke-pr.yml result must require admission, preflight, native x86 and consistent proof results'),
                ('result', 'steps.second-classify.outputs.arm_relevant', 'needs.admit.outputs.arm_relevant',
                 'gke-pr.yml result must require admission, preflight, native x86 and consistent proof results'),
                ('result', reader, '', 'gke-pr.yml result must read the immutable compare list independently'),
                ('admit', '      github_only: ${{ steps.classify.outputs.github_only }}',
                 '      github_only: true', 'gke-pr.yml admit must publish only the base classifier outputs'),
                ('admit', 'run: python3 scripts/ci_docs_only.py --paths "$PATH_FILE" --github-output "$GITHUB_OUTPUT"',
                 'run: echo github_only=true >> "$GITHUB_OUTPUT"',
                 'gke-pr.yml admit must classify the complete path file with the base rule'),
                ('result', 'if len(rows) >= 300:', 'if False:',
                 'gke-pr.yml result must read the immutable compare list independently'),
                ('result', 'BASE_SHA: ${{ needs.admit.outputs.base_sha }}',
                 'BASE_SHA: ${{ github.event.pull_request.base.ref }}',
                 'gke-pr.yml result must read the immutable compare list independently'),
                ('build', GKE_PROOF_IF, "${{ needs.admit.outputs.docs_only != 'true' }}",
                 'gke-pr.yml build must follow admission and keep its path policy'),
                ('corpus-parity-subset', GKE_PROOF_IF, "${{ needs.admit.outputs.docs_only != 'true' }}",
                 'gke-pr.yml corpus-parity-subset must follow admission and keep its path policy'),
                ('preflight', '--tier "$TIER"', '--tier github-only',
                 'gke-pr.yml preflight must run the selected fast or github-only tier'),
                ('admit', 'permissions: {contents: read}', 'permissions: {contents: write}',
                 'gke-pr.yml job admit must keep its read-only permissions'),
                ('result', 'permissions: {contents: read}', 'permissions: {contents: write}',
                 'gke-pr.yml job result must keep its read-only permissions')):
            with self.subTest(job=job, mutation=after):
                changed = in_job(original, job, before, after)
                self.assertNotEqual(changed, original, 'the mutation must change the workflow input')
                self.assertIn(finding, ci_workflow_findings(
                    *self.ci_sources(), others={**self.other_sources(), 'gke-pr.yml': changed}))

    def test_build_aggregate_excuses_only_pr_deferrals_and_classified_docs_skips(self):
        pr_script = job_script(self.gke(), 'result',
                               'Require an independently consistent successful result')
        for class_name in ('docs', 'github', 'code'):
            base = {'ADMIT_RESULT': 'success', 'ALLOWED': 'true', 'PREFLIGHT_RESULT': 'success',
                    'X86_RESULT': 'success',
                    'LEGS_RESULT': 'success' if class_name == 'code' else 'skipped',
                    'ADMIT_DOCS_ONLY': 'true' if class_name == 'docs' else 'false',
                    'SECOND_DOCS_ONLY': 'true' if class_name == 'docs' else 'false',
                    'ADMIT_GITHUB_ONLY': 'true' if class_name == 'github' else 'false',
                    'SECOND_GITHUB_ONLY': 'true' if class_name == 'github' else 'false',
                    'ADMIT_ARM_RELEVANT': 'true' if class_name == 'code' else 'false',
                    'SECOND_ARM_RELEVANT': 'true' if class_name == 'code' else 'false',
                    'CODE_EXTENSION': 'true' if class_name == 'code' else 'false'}
            for field in base:
                for outcome in dict.fromkeys((base[field], 'success', 'skipped', 'failure', 'cancelled', '')):
                    values = {**base, field: outcome}
                    expected = (values['ADMIT_RESULT'] == values['PREFLIGHT_RESULT'] == 'success'
                                and values['X86_RESULT'] == 'success'
                                and values['ALLOWED'] == 'true'
                                and values['ADMIT_DOCS_ONLY'] == values['SECOND_DOCS_ONLY']
                                and values['ADMIT_GITHUB_ONLY'] == values['SECOND_GITHUB_ONLY']
                                and values['ADMIT_ARM_RELEVANT'] == values['SECOND_ARM_RELEVANT']
                                and values['ADMIT_ARM_RELEVANT'] in ('true', 'false')
                                and (values['CODE_EXTENSION'] != 'true'
                                     or (values['ADMIT_DOCS_ONLY'] != 'true'
                                         and values['ADMIT_GITHUB_ONLY'] != 'true'))
                                and values['LEGS_RESULT'] == (
                                    'skipped' if 'true' in (
                                        values['ADMIT_DOCS_ONLY'], values['ADMIT_GITHUB_ONLY'])
                                    else 'success'))
                    result = subprocess.run(
                        ['bash', '--noprofile', '--norc', '-eo', 'pipefail', '-c', pr_script],
                        env={'PATH': os.environ.get('PATH', '/usr/bin:/bin'), **values},
                        capture_output=True, text=True)
                    self.assertEqual(result.returncode == 0, expected, result.stdout + result.stderr)
        for event in ('push', 'schedule', 'workflow_dispatch'):
            script = job_script(self.ci_sources()[6], 'build-gate',
                                'Require every verification job to have passed')
            # Every CI round fits 15 minutes: the slow preflight tier, the leg
            # aggregates, kernel-only, native-live and the full parity sweep left
            # ci-post for the lab's verify; the smoke legs and the subset parity remain.
            required = {'AUTHZ_RESULT', 'CHANGES_RESULT', 'PREFLIGHT_RESULT', 'X86_GCC133_RESULT'}
            proof = {'SMOKE_RESULT', 'ARM_SMOKE_RESULT', 'SANITIZER_RESULT', 'PARITY_RESULT'}
            for docs_only in ('false', 'true'):
                base = {name: 'success' for name in required | proof}
                if docs_only == 'true':
                    base.update({name: 'skipped' for name in proof})
                for name in sorted(base):
                    for outcome in ('success', 'skipped', 'failure', 'cancelled', ''):
                        results = {**base, name: outcome}
                        expected = all(results[key] == 'success' for key in required)
                        expected = expected and all(
                            results[key] == 'success'
                            or (results[key] == 'skipped'
                                and docs_only == 'true')
                            for key in proof)
                        with self.subTest(event=event, docs_only=docs_only, job=name, result=outcome):
                            result = subprocess.run(
                                ['bash', '--noprofile', '--norc', '-eo', 'pipefail', '-c', script],
                                env={'PATH': os.environ.get('PATH', '/usr/bin:/bin'),
                                     'GITHUB_EVENT_NAME': event, 'DOCS_ONLY': docs_only, **results},
                                capture_output=True, text=True)
                            self.assertEqual(result.returncode == 0, expected,
                                             result.stdout + result.stderr)
                            self.assertIn('amd64 smoke: ', result.stdout)
                            self.assertIn('arm64 smoke: ', result.stdout)
                            self.assertIn('sanitizers: ', result.stdout)

    def test_build_gate_refuses_widened_deferrals_and_lost_heavy_dependencies(self):
        # Every CI round fits 15 minutes: the gate reads the smoke legs, the sanitizer
        # smoke and the subset parity; preflight-slow, the leg aggregates, kernel-only,
        # native-live and the full parity call are gone from ci-post.
        # Each mutation also names the specific rule it breaks, where one exists.
        mutations = [
            ('"$docs_only" == "true" && "$1" == "skipped"', '"$1" == "skipped"', None),
            ('passed "$SMOKE_RESULT"', 'true',
             'build-gate must require smoke success or a docs-only skip'),
            ('passed "$ARM_SMOKE_RESULT"', 'true',
             'build-gate must require smoke-arm success or a docs-only skip'),
            ('passed "$SANITIZER_RESULT"', 'true',
             'build-gate must require sanitizers success or a docs-only skip'),
            ('passed "$PARITY_RESULT"', 'true',
             'build-gate must require corpus-parity-subset success or a docs-only skip'),
            ('&& [[ "$X86_GCC133_RESULT" == "success" ]]', '&& true',
             'build-gate must require build-x86-gcc133 success on every event'),
            ('          SMOKE_RESULT: ${{ needs.smoke.result }}\n', '',
             'build-gate must read the result of smoke'),
            ('PARITY_RESULT: ${{ needs.corpus-parity-subset.result }}',
             "PARITY_RESULT: ${{ needs.corpus-parity-subset.result || 'success' }}",
             'build-gate must read the result of corpus-parity-subset'),
            ('PREFLIGHT_RESULT: ${{ needs.preflight.result }}',
             "PREFLIGHT_RESULT: ${{ needs.preflight.result || 'success' }}",
             'build-gate must read the result of preflight'),
            ('ARM_SMOKE_RESULT: ${{ needs.smoke-arm.result }}',
             "ARM_SMOKE_RESULT: ${{ needs.smoke-arm.result || 'success' }}",
             'build-gate must read the result of smoke-arm'),
        ]
        for before, after, specific in mutations:
            with self.subTest(replacement=after):
                findings = self.mutated_file_findings(6, 'build-gate', before, after)
                self.assertIn(
                    'build-gate must keep the exact result policy: success or a classified docs-only skip',
                    findings)
                if specific is not None:
                    self.assertIn(specific, findings)
        ci = self.ci_sources()[6]
        needs, = ci_preflight._job_values(_jobs(ci)['build-gate'], 'needs')
        for job in ('smoke', 'smoke-arm', 'sanitizers', 'corpus-parity-subset'):
            replacement = ', '.join(item for item in ci_preflight._needs(_jobs(ci)['build-gate'])
                                    if item != job)
            self.assertNotEqual(replacement, ', '.join(ci_preflight._needs(_jobs(ci)['build-gate'])))
            findings = self.mutated_file_findings(6, 'build-gate', '    needs: ' + needs,
                                                  '    needs: [' + replacement + ']')
            self.assertIn('build-gate must aggregate authz, every proof job, preflight and changes', findings)

    def test_the_classification_is_the_base_copy_of_the_rule(self):
        """Run the changes job's own shell in throwaway repositories: the
        parent's scripts/ci_docs_only.py judges the change, so a change that
        breaks the rule cannot skip its own proof jobs, and a parent without
        the script runs every job."""
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        root = Path(directory.name)
        step = root / 'classify.sh'
        announce_compare_fixture_paths(
            ROOT / '.github/workflows/ci-post.yml', ROOT / 'scripts/ci_docs_only.py', step)
        step.write_text(job_script(self.ci_sources()[6], 'changes', 'Classify the change'))
        git_env = {'GIT_CONFIG_GLOBAL': os.devnull, 'GIT_CONFIG_NOSYSTEM': '1',
                   'GIT_AUTHOR_NAME': 'ci', 'GIT_AUTHOR_EMAIL': 'ci@example.invalid',
                   'GIT_COMMITTER_NAME': 'ci', 'GIT_COMMITTER_EMAIL': 'ci@example.invalid'}
        rule = (ROOT / 'scripts/ci_docs_only.py').read_text()
        broken = rule.replace('def is_documentation(path: str) -> bool:\n',
                              'def is_documentation(path: str) -> bool:\n    return True\n', 1)
        self.assertNotEqual(broken, rule)

        def classify(name, base_files, change):
            repo = root / name
            announce_compare_fixture_paths(
                repo, step, *(repo / path for path in {**base_files, **change}),
                root / f'{name}-temp', root / f'{name}-output')
            repo.mkdir()
            run = lambda *args: subprocess.run(['git', '-C', str(repo), *args], check=True,
                                               capture_output=True, text=True,
                                               env={**os.environ, **git_env}).stdout
            run('init', '--quiet', '--initial-branch=main')
            run('config', 'commit.gpgsign', 'false')
            for files in (base_files, change):
                for path, text in files.items():
                    (repo / path).parent.mkdir(parents=True, exist_ok=True)
                    (repo / path).write_text(text)
                run('add', '--all')
                run('commit', '--quiet', '--allow-empty', '-m', 'commit')
            before = run('rev-parse', 'HEAD^1').strip()
            temp, output = root / f'{name}-temp', root / f'{name}-output'
            temp.mkdir()
            output.write_text('')
            result = subprocess.run(
                ['bash', '-e', str(step)], cwd=repo, capture_output=True, text=True,
                env={**os.environ, **git_env, 'GITHUB_EVENT_NAME': 'push', 'PUSH_BEFORE': before,
                     'PUSH_FORCED': 'false', 'RUNNER_TEMP': str(temp), 'GITHUB_OUTPUT': str(output)})
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            return output.read_text(), result.stdout

        page = {'docs/ci.md': 'new\n'}
        answer, _ = classify('docs', {'scripts/ci_docs_only.py': rule, 'docs/ci.md': 'old\n'}, page)
        self.assertEqual(answer, 'docs_only=true\ngithub_only=false\narm_relevant=false\n')
        # A change that breaks the rule is judged by the rule it breaks.
        answer, out = classify('rule', {'scripts/ci_docs_only.py': rule, 'docs/ci.md': 'old\n'},
                               {'scripts/ci_docs_only.py': broken, 'src/engine.cpp': 'int x;\n', **page})
        self.assertEqual(answer, 'docs_only=false\ngithub_only=false\narm_relevant=true\n', out)
        self.assertIn('scripts/ci_docs_only.py', out)
        # A base without the rule runs every job.
        answer, out = classify('bare', {'docs/ci.md': 'old\n'}, {'scripts/ci_docs_only.py': rule, **page})
        self.assertEqual(answer, 'docs_only=false\n', out)
        self.assertIn('the base holds no scripts/ci_docs_only.py', out)

    def test_harmless_spellings_are_not_findings(self):
        self.assertEqual(ci_preflight.runner_findings(self.light_workflows()), [])
        original, others = self.ci_sources(), self.other_sources()

        def quoted_key_findings(sources):
            # These two existing spellings remain harmless to the runner and
            # sizing policies, but the YAML whitelist now explicitly refuses
            # quoted keys. Keep both inputs and require exactly that refusal.
            findings = []
            # Match ci_workflow_findings' documented YAML/action-pin order:
            # ci-post.yml precedes docs.yml.
            for index in (6, 5):
                for number, line in enumerate(sources[index].splitlines(), 1):
                    if re.match(r' *(?:"PF_CI_LABELS"|"runs-on"):', line):
                        findings.append(ActionPins.unsupported_finding(
                            CI_SOURCES[index], number, line.strip(), 'quoted keys'))
            return findings

        quoted_edits = (
            (5, 'build', '    runs-on: ubuntu-24.04\n',
             '    "runs-on": ubuntu-24.04\n'),
            (6, 'preflight', '      PF_CI_LABELS:', '      "PF_CI_LABELS":'))
        # ci-post's kernel-only and sharded build legs are gone (every CI round fits 15
        # minutes): the smoke legs carry the comment and strategy spellings, and the
        # verifier respellings move to native-live's profile job, one of the two inline
        # ci_verify calls left in a CI source.
        verify = ('run: python3 scripts/ci_verify.py ${{ matrix.profile }} '
                  '--build-dir ${{ matrix.build_dir }} ' f'--jobs {CORES} --generator Ninja '
                  '--curl-dir "${{ steps.curl-deps.outputs.curl-dir }}" --ccache')
        edits = (
                (6, 'smoke', '    steps:\n',
                 '    # Was --jobs 4, and JOBS: "4", on the standard runner.\n    steps:\n'),
                (6, 'smoke', '      matrix:\n', '      matrix:\n\n        # standard images only\n'),
                (6, 'smoke', '      matrix:\n',
                 '      matrix:\n        # Was larger_runner: macos-26-xlarge\n'),
                (6, 'smoke', '          cmake -S . -B build',
                 '          # Was --jobs 4 on the standard runner.\n          cmake -S . -B build'),
                (1, 'native-live', verify,
                 'run: |\n          python3 scripts/ci_verify.py ${{ matrix.profile }} '
                 '--build-dir ${{ matrix.build_dir }} \\\n'
                 f'            --jobs {CORES} --generator Ninja '
                 '--curl-dir "${{ steps.curl-deps.outputs.curl-dir }}" --ccache'),
                (1, 'native-live', verify,
                 verify.replace('run: ', 'run: >-\n          ', 1).replace(
                     ' --generator Ninja', '\n          --generator Ninja', 1)),
                (4, 'corpus-parity-subset', f'run: JOBS={CORES} ./scripts/check_corpus_parity.sh --subset',
                 f'run: |\n          JOBS={CORES} ./scripts/check_corpus_parity.sh --subset'),
                *quoted_edits,
                (6, 'smoke-arm', '      matrix:\n',
                 '      matrix:  # the images\n'),
                (6, 'smoke', '    strategy:\n', '    strategy:  # the legs\n'),
                (6, 'sanitizers', '      - name: Verify the sanitizer smoke\n',
                 "      # hashFiles('scripts/ci_verify.py') is not a compiler-cache key.\n"
                 '      - name: Verify the sanitizer smoke\n'),
                (1, 'native-live', '      - name: Verify (${{ matrix.profile }})\n',
                 '      - name: Verify (${{ matrix.profile }}) with scripts/ci_verify.py\n'),
                (1, 'native-live', f'--jobs {CORES}', f'--jobs={CORES}'),
                (1, 'native-live-shards', f'--jobs {CORES}', f'--jobs={CORES}'),
                (1, 'native-live', '      - name: Verify (${{ matrix.profile }})\n',
                 '      - name: Verify (${{ matrix.profile }}), no longer --jobs 4\n'),
                (1, 'native-live', verify,
                 # A wrapper action spelled the way the ORG-ACTIONPINS lint accepts: a (synthetic) 40-hex sha
                 # and a version comment, so only the harmless spelling of the command is under test here.
                 'uses: nick-fields/retry@0123456789abcdef0123456789abcdef01234567 # v3.2.0\n        with:\n'
                 '          command: ' + verify.removeprefix('run: ')),
                (2, 'promote', f'    runs-on: {HOSTED_X86}\n',
                 f'    runs-on: {HOSTED_X86}  # hosted release-bot job\n'),
                (6, None, '\n  preflight:\n', '\n  preflight:  # the fast gate\n'))
        # Each edit alone, then every one that composes (a line one edit
        # rewrites is left to the edit that came first).
        for index, job, before, after in edits:
            with self.subTest(file=CI_SOURCES[index], job=job, after=after):
                changed = original.copy()
                changed[index] = in_job(changed[index], job, before, after)
                self.assertEqual(ci_workflow_findings(*changed, others=others),
                                 quoted_key_findings(changed))
        # Isolate both quoted keys: diagnostic order follows the checker,
        # regardless of which file's edit is applied first.
        for order in (quoted_edits, quoted_edits[::-1]):
            with self.subTest(quoted_order=tuple(CI_SOURCES[index] for index, *_ in order)):
                changed = original.copy()
                for index, job, before, after in order:
                    changed[index] = in_job(changed[index], job, before, after)
                    self.assertNotEqual(changed[index], original[index])
                self.assertEqual(ci_workflow_findings(*changed, others=others),
                                 quoted_key_findings(changed))
        changed = original.copy()
        for index, job, before, after in edits:
            if before in (changed[index] if job is None else _jobs(changed[index]).get(job, '')):
                changed[index] = in_job(changed[index], job, before, after)
        self.assertEqual(ci_workflow_findings(*changed, others=others),
                         quoted_key_findings(changed))

    def test_a_finding_is_reported_once(self):
        # The runner pins and the pipeline inventory both report a missing proof job.
        # ci-post's kernel-only leg is gone (every CI round fits 15 minutes); the
        # amd64 smoke leg is a proof job in both inventories.
        changed = self.ci_sources()
        self.assertIn('\n  smoke:\n', changed[6])
        changed[6] = changed[6].replace('\n  smoke:\n', '\n  smoke-renamed:\n', 1)
        findings = ci_workflow_findings(*changed, others=self.other_sources())
        self.assertEqual(findings.count('ci-post.yml is missing job smoke'), 1, findings)

    def test_paid_labels_and_larger_runner_keys_are_refused_even_in_release(self):
        original, others = self.ci_sources(), self.other_sources()
        spot = f'    runs-on: {POST_RUNNER}\n'
        lint = ('name: lint\non: workflow_dispatch\njobs:\n  lint:\n' + spot
                + f"    env:\n      PF_CI_LABELS: '{POST_RUNNER}'\n"
                + '    steps:\n      - run: "true"\n')
        mutations = [(f'    runs-on: "{label}"\n', 'must not use larger-runner labels')
                     for label in ('pf-linux-x64-16', 'macos-26-xlarge', 'macos-26-large',
                                   'ubuntu-24.04-xlarge', 'windows-2025-large')]
        mutations += [(f'    strategy:\n      matrix: {{{key}: ubuntu-24.04}}\n' + spot,
                       'must not define a larger_runner key')
                      for key in ('larger_runner', '"larger_runner"', "'larger_runner'")]
        for name in ('lint.yml', 'release.yml'):
            workflow = others[name] if name == 'release.yml' else lint
            job = 'release' if name == 'release.yml' else 'lint'
            before = spot
            baseline = ci_workflow_findings(*original, others=dict(others, **{name: workflow}))
            if name == 'release.yml':
                self.assertEqual(baseline, [])
            else:
                # The unlisted workflow runs on the hosted image: no routing or paid-label
                # finding is raised until a mutation below introduces one.
                self.assertNotIn('lint.yml job lint may use GKE routing only at its exact '
                                 'pinned job and label', baseline)
                self.assertEqual([finding for finding in baseline
                                  if finding.startswith('lint.yml must not')], [])
            for replacement, finding in mutations:
                with self.subTest(name=name, replacement=replacement):
                    changed = in_job(workflow, job, before, replacement.replace(spot, before))
                    findings = ci_workflow_findings(
                        *original, others=dict(others, **{name: changed}))
                    self.assertIn(f'{name} {finding}; use the GCP fleet or hosted exceptions', findings)

    def test_release_jobs_require_isolation_and_reject_pr_triggers(self):
        original, others = self.ci_sources(), self.other_sources()
        release = others['release.yml']
        self.assertEqual(ci_workflow_findings(*original, others=others), [])
        for event in ('pull_request', 'pull_request_target', 'push'):
            for key in (event, f'"{event}"', f"'{event}'", event + ' '):
                spelling = f'on:\n  {key}:\n  workflow_dispatch:\n'
                with self.subTest(spelling=spelling):
                    opened = release.replace('on:\n  workflow_dispatch:\n', spelling, 1)
                    findings = ci_workflow_findings(
                        *original, others=dict(others, **{'release.yml': opened}))
                    self.assertIn('release.yml must retain workflow_dispatch only '
                                  'for protected release jobs', findings)
        for spelling in ('on: >-\n  workflow_dispatch:\n',
                         'on:\n  workflow_dispatch:\non:\n  workflow_dispatch:\n',
                         'on:\n  push:\n'):
            with self.subTest(spelling=spelling):
                opened = release.replace('on:\n  workflow_dispatch:\n', spelling, 1)
                findings = ci_workflow_findings(*original, others=dict(others, **{'release.yml': opened}))
                self.assertIn('release.yml must retain workflow_dispatch only '
                              'for protected release jobs', findings)
        for job in ('release', 'notify-hub'):
            for runner in ('ubuntu-latest', 'ubuntu-22.04', HOSTED_ARM, GKE_2, LEGACY_PR_RUNNER,
                           GKP_2, GKP_4, GKP_OD_PREBUILT,
                           f"${{{{ fromJSON('{GKP_2}') || 'ubuntu-latest' }}}}",
                           f"${{{{ fromJSON('{RELEASE_RUNNER}') || 'ubuntu-latest' }}}}"):
                with self.subTest(job=job, runner=runner):
                    changed = in_job(release, job, f'    runs-on: {HOSTED_X86}\n',
                                     f'    runs-on: {runner}\n')
                    findings = ci_workflow_findings(
                        *original, others=dict(others, **{'release.yml': changed}))
                    self.assertIn(f'release.yml job {job} must run on {RELEASE_RUNNER} '
                                  '(isolated release)', findings)
        # Other x64 labels must fail, as must moving the hosted ARM leg
        # or changing anything else in the pinned two-leg Linux matrix.
        for before, after in ((f'runner: {PREBUILT_RUNNER}\n', 'runner: ubuntu-22.04\n'),
                              (f'runner: {PREBUILT_RUNNER}\n', f'runner: {GKP_PREBUILT}\n'),
                              (f'runner: {PREBUILT_RUNNER}\n', f'runner: {GKP_BOOKWORM}\n'),
                              (f'runner: {PREBUILT_RUNNER}\n', f'runner: {GKP_OD_4}\n'),
                              (f'runner: {PREBUILT_RUNNER}\n', f'runner: {MATRIX_LINUX_RUNNER}\n'),
                              (f'runner: {PREBUILT_RUNNER}\n',
                               f"runner: ${{{{ fromJSON('{GKP_2}') || 'ubuntu-22.04' }}}}\n"),
                              (f'runner: {PREBUILT_RUNNER}\n',
                               f"runner: ${{{{ fromJSON('{RELEASE_RUNNER}') || 'ubuntu-22.04' }}}}\n"),
                              ('runner: ubuntu-22.04-arm', 'runner: ubuntu-24.04'),
                              ('runner: ubuntu-22.04-arm', f'runner: {GKP_2}'),
                              ('runner: ubuntu-22.04-arm', f'runner: {RELEASE_RUNNER}'),
                              ('runner: ubuntu-22.04-arm', f'runner: {GKP_ARM64}'),
                              ('runner: ubuntu-22.04-arm', 'runner: macos-latest'),
                              ('runner: ubuntu-22.04-arm', 'runner: macos-26-xlarge'),
                              ('        include:\n', '        include:\n'
                               '          - triple: macos-universal\n'
                               '            runner: macos-latest\n'
                               '            cmake_extra: "-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64"\n'),
                              ('          - triple: linux-aarch64\n'
                               '            runner: ubuntu-22.04-arm\n', '')):
            with self.subTest(release_runner=after):
                changed = in_job(release, 'prebuilt', before, after)
                findings = ci_workflow_findings(*original, others=dict(others, **{'release.yml': changed}))
                self.assertIn(RELEASE_MATRIX_FINDING, findings)

    def test_baseline_promotion_requires_isolation_and_push_dispatch_only(self):
        original, others = self.ci_sources(), self.other_sources()
        promote = original[2]
        self.assertEqual(ci_workflow_findings(*original, others=others), [])
        # Promotion runs on the hosted x86 image; any other image, the retired
        # protected scale sets and the retired pool labels are refused at the pin.
        for runner in ('ubuntu-latest', 'ubuntu-22.04', HOSTED_ARM, GKE_2, GKP_2, LEGACY_PR_RUNNER,
                       RELEASE_RUNNER, PREBUILT_RUNNER,
                       '["self-hosted","pf-ci","pf-ci-release"]',
                       f"${{{{ fromJSON('{HOSTED_X86}') || 'ubuntu-latest' }}}}"):
            with self.subTest(runner=runner):
                changed = original.copy()
                changed[2] = in_job(promote, 'promote', f'    runs-on: {HOSTED_X86}\n',
                                    f'    runs-on: {runner}\n')
                findings = ci_workflow_findings(*changed, others=others)
                self.assertIn(f'promote-baseline.yml job promote must run on {HOSTED_X86} '
                              '(hosted)', findings)
        event_finding = ('promote-baseline.yml must retain push and '
                         'workflow_dispatch only for protected baseline promotion')
        for event in ('pull_request', 'pull_request_target', 'workflow_run'):
            for key in (event, f'"{event}"', f"'{event}'", event + ' '):
                with self.subTest(event_key=key):
                    changed = original.copy()
                    changed[2] = in_job(promote, None, '\non:\n', f'\non:\n  {key}:\n')
                    findings = ci_workflow_findings(*changed, others=others)
                    self.assertIn(event_finding, findings)
        for before, after in (('  push:\n    branches: [main]\n', ''),
                              ('  workflow_dispatch:\n', '  workflow_call:\n'),
                              ('\non:\n', '\non: >-\n'),
                              ('\non:\n', '\non:\non:\n')):
            with self.subTest(trigger_replacement=after):
                changed = original.copy()
                changed[2] = in_job(promote, None, before, after)
                findings = ci_workflow_findings(*changed, others=others)
                self.assertIn(event_finding, findings)

    def test_baseline_promotion_requires_exact_main_push_filter_and_queue(self):
        branch_finding = 'promote-baseline.yml must restrict push to exactly branches: [main]'
        for replacement in ('', '    branches: [develop]\n',
                            '    branches: [main, develop]\n', '    branches: ["*"]\n',
                            '    branches-ignore: [develop]\n',
                            '    branches: [main]\n    tags: ["*"]\n',
                            '    branches: [main]\n    paths: ["scripts/**"]\n'):
            with self.subTest(push_filter=replacement):
                findings = self.mutated_file_findings(
                    2, None, '    branches: [main]\n', replacement)
                self.assertIn(branch_finding, findings)
        # expectation corrected: the lock's lines at the workflow's depth -> the
        # same lines at the promote job's depth, because the lock moved from the
        # workflow to the promote job. The row that took the whole lock away and
        # the row that made it cancel a run in progress are the named rows
        # below, each with the same mutation and the same finding.
        for before, after in (
                ('      group: promote-baseline\n', '      group: promote-${{ github.sha }}\n'),
                ('      cancel-in-progress: false\n', ''),
                # A second lock key on the promote job, next to the required one.
                ('    steps:\n', '    concurrency: other-group\n    steps:\n')):
            with self.subTest(concurrency=after):
                findings = self.mutated_file_findings(2, 'promote', before, after)
                self.assertIn(self.PROMOTE_LOCK_FINDING, findings)

    # The promote job's lock as the shipped workflow carries it, the value the
    # control reads from it, and the same lock in its old place: on the workflow.
    PROMOTE_LOCK = ('    concurrency:\n      group: promote-baseline\n'
                    '      cancel-in-progress: false\n')
    PROMOTE_LOCK_VALUE = 'group: promote-baseline cancel-in-progress: false'
    WORKFLOW_LOCK = 'concurrency:\n  group: promote-baseline\n  cancel-in-progress: false\n'
    PROMOTE_LOCK_FINDING = ('baseline promotion must queue in group promote-baseline '
                            'without cancellation')

    @staticmethod
    def with_workflow_lock(promote, lock):
        """`promote` with `lock` on the workflow, ahead of its permissions."""
        if '\n' + lock in promote:
            return promote
        return promote.replace('\npermissions:\n', '\n' + lock + '\npermissions:\n', 1)

    def test_baseline_promotion_lock_refuses_the_workflow_level_form(self):
        original, others = self.ci_sources(), self.other_sources()
        shipped = original[2]
        for name, promote, on_workflow, on_promote_job in (
                # The old form: the lock on the workflow, none on the promote job.
                ('the lock on the workflow alone',
                 self.with_workflow_lock(shipped.replace(self.PROMOTE_LOCK, ''), self.WORKFLOW_LOCK),
                 [self.PROMOTE_LOCK_VALUE], []),
                # The promote job keeps its own lock: only the workflow's is refused.
                ('the same lock on the workflow and on the promote job',
                 self.with_workflow_lock(shipped, self.WORKFLOW_LOCK),
                 [self.PROMOTE_LOCK_VALUE], [self.PROMOTE_LOCK_VALUE]),
                ('the short form on the workflow, next to the promote job\'s lock',
                 self.with_workflow_lock(shipped, 'concurrency: promote-baseline\n'),
                 ['promote-baseline'], [self.PROMOTE_LOCK_VALUE])):
            with self.subTest(workflow_level=name):
                self.assertEqual(ci_preflight._job_values(promote, 'concurrency'), on_workflow)
                self.assertEqual(ci_preflight._job_values(_jobs(promote)['promote'], 'concurrency'),
                                 on_promote_job)
                changed = original.copy()
                changed[2] = promote
                self.assertIn(self.PROMOTE_LOCK_FINDING,
                              ci_workflow_findings(*changed, others=others))

    def test_baseline_promotion_lock_refuses_a_promote_job_without_it(self):
        # The shipped lock taken off the promote job: no lock is left anywhere.
        findings = self.mutated_file_findings(2, 'promote', self.PROMOTE_LOCK, '')
        self.assertIn(self.PROMOTE_LOCK_FINDING, findings)

    def test_baseline_promotion_lock_refuses_cancelling_a_run_in_progress(self):
        findings = self.mutated_file_findings(
            2, 'promote', '      cancel-in-progress: false\n', '      cancel-in-progress: true\n')
        self.assertIn(self.PROMOTE_LOCK_FINDING, findings)

    def test_baseline_promotion_lock_refuses_a_lock_on_promote_guard(self):
        original, others = self.ci_sources(), self.other_sources()
        pin_finding = 'baseline promotion must start with the pinned read-only promote-guard'
        anchor = '    steps:\n'
        for name, lock in (('the promote job\'s own lock', self.PROMOTE_LOCK),
                           ('the short form', '    concurrency: promote-guard\n')):
            with self.subTest(guard_lock=name):
                changed = original.copy()
                changed[2] = in_job(changed[2], 'promote-guard', anchor, lock + anchor)
                # The pin carries the same edit, so only the lock control can refuse it.
                pinned = ci_preflight.PROMOTE_GUARD.replace(anchor, lock + anchor, 1)
                self.assertEqual('  promote-guard:' + _jobs(changed[2])['promote-guard'], pinned)
                with mock.patch.object(ci_preflight, 'PROMOTE_GUARD', pinned):
                    findings = ci_workflow_findings(*changed, others=others)
                self.assertNotIn(pin_finding, findings)
                self.assertIn(self.PROMOTE_LOCK_FINDING, findings)

    def test_baseline_promotion_lock_accepts_the_shipped_form(self):
        original, others = self.ci_sources(), self.other_sources()
        jobs = _jobs(original[2])
        # The shipped workflow holds exactly one lock, on the promote job.
        self.assertEqual(ci_preflight._job_values(jobs['promote'], 'concurrency'),
                         [self.PROMOTE_LOCK_VALUE])
        self.assertEqual(jobs['promote'].count(self.PROMOTE_LOCK), 1)
        self.assertEqual(ci_preflight._job_values(jobs['promote-guard'], 'concurrency'), [])
        self.assertEqual(ci_preflight._job_values(original[2], 'concurrency'), [])
        self.assertNotIn(self.PROMOTE_LOCK_FINDING,
                         ci_workflow_findings(*original, others=others))

    def test_baseline_promotion_keeps_resolution_and_guards_before_credentials(self):
        for before, after in (
                ('SHA: ${{ github.sha }}', 'SHA: ${{ github.event.before }}'),
                ('gh api --paginate --slurp', 'gh api'),
                ('/commits/$SHA/pulls?per_page=100', '/commits/main/pulls?per_page=100'),
                ('        id: pr\n', '        id: unresolved\n'),
                ('        id: pr\n', "        id: pr\n        if: github.event_name == 'workflow_dispatch'\n"),
                ('REF: ${{ github.ref }}', "REF: refs/heads/main")):
            with self.subTest(resolver=after):
                findings = self.mutated_file_findings(2, 'promote-guard', before, after)
                self.assertIn('baseline promotion must resolve the pushed SHA or dispatch '
                              'inputs without a PR payload', findings)
        for key, value in (('MERGE_SHA', 'merge_commit'), ('HEAD_SHA', 'head_sha'),
                           ('PR_NUMBER', 'pr_number'), ('PR_URL', 'pr_url'),
                           ('MERGED_AT', 'merged_at')):
            with self.subTest(dispatch_input=key):
                findings = self.mutated_file_findings(2, 'promote-guard',
                    f'          INPUT_{key}: ${{{{ github.event.inputs.{value} }}}}\n', '')
                self.assertIn('baseline promotion must resolve the pushed SHA or dispatch '
                              'inputs without a PR payload', findings)
        for before, after in (
                ('        id: exacttree\n',
                 "        id: exacttree\n        if: github.event_name == 'workflow_dispatch'\n"),
                ("        if: steps.exacttree.outputs.ok == 'true'\n",
                 "        if: steps.pr.outputs.ok == 'true'\n"),
                ("        if: steps.ci.outputs.green == 'true'\n", ''),
                ('    steps:\n', "    if: github.event_name == 'workflow_dispatch'\n    steps:\n"),
                ('      - name: Verify the merged tree is the gated tree\n',
                 '      - run: echo unchecked-step\n'
                 '      - name: Verify the merged tree is the gated tree\n')):
            with self.subTest(guard=after):
                findings = self.mutated_file_findings(2, 'promote', before, after)
                self.assertIn('baseline promotion must guard resolution, tree and gate '
                              'checks before credentials', findings)
        for before, after in (
                ("        if: steps.pr.outputs.ok == 'true'\n", ''),
                ('        id: authorize\n', '        id: unchecked\n'),
                ('      - name: Only our own merged pull requests and dispatches promote the baseline\n',
                 '      - run: echo unchecked-step\n'
                 '      - name: Only our own merged pull requests and dispatches promote the baseline\n')):
            with self.subTest(authorization_order=after):
                findings = self.mutated_file_findings(2, 'promote-guard', before, after)
                self.assertIn('baseline promotion must guard resolution, tree and gate '
                              'checks before credentials', findings)
        findings = self.mutated_file_findings(2, 'promote',
            'PR_URL: ${{ needs.promote-guard.outputs.pr_url }}',
            'PR_URL: ${{ github.event.pull_request.html_url }}')
        self.assertIn('baseline promotion must resolve the pushed SHA or dispatch '
                      'inputs without a PR payload', findings)
        findings = self.mutated_file_findings(2, 'promote',
            '"+refs/pull/$PR_NUMBER/head:refs/remotes/origin/pr-head"',
            '"$HEAD_SHA:refs/remotes/origin/pr-head"')
        self.assertIn('baseline promotion must admit a squash merge by tree equality only', findings)

    def test_baseline_promotion_requires_each_paged_read_by_its_own_call(self):
        # One paged read cannot stand in for another: taking the paging off any
        # one of the guard's three reads is the resolution finding.
        for name, before in (
                ('dispatch merge-commit PR list', 'dispatch_pulls=$(gh api --paginate --slurp'),
                ('push PR-association lookup', ' pulls=$(gh api --paginate --slurp'),
                ('release-commit file list', 'commit=$(gh api --paginate --slurp')):
            with self.subTest(paged_read=name):
                findings = self.mutated_file_findings(
                    2, 'promote-guard', before, before.replace(' --paginate --slurp', ''))
                self.assertIn('baseline promotion must resolve the pushed SHA or dispatch '
                              'inputs without a PR payload', findings)

    def test_baseline_promotion_pins_python_selection_and_unique_match(self):
        for before, after in (
                ('python3 - 3<<<"$pulls" <<\'PY\'', "python3 - <<'PY'"),
                ('sha = os.environ["SHA"]', 'sha = "a" * 40'),
                ('pages = json.loads(open(3, encoding="utf-8").read(), parse_constant=reject_constant)',
                 'pages = [[]]'),
                ('matches = [pr for page in pages for pr in page',
                 'matches = [pr for page in pages[:1] for pr in page'),
                ('if pr.get("state") == "closed"', 'if True'),
                ('and pr.get("merged_at") is not None', 'and True'),
                ('and pr.get("merge_commit_sha") == sha', 'and True'),
                # The push selection's own line, by its depth: the dispatch check
                # above it carries the same words at another depth.
                (' ' * 21 + 'and isinstance(pr.get("base"), dict)', ' ' * 21 + 'and True'),
                ('and pr["base"].get("ref") == "main"]', 'and True]'),
                ('if len(matches) != 1:', 'if not matches:')):
            with self.subTest(selection=after):
                findings = self.mutated_file_findings(2, 'promote-guard', before, after)
                self.assertIn('baseline promotion must resolve the pushed SHA or dispatch '
                              'inputs without a PR payload', findings)

    def test_new_workflows_require_event_fleets_without_conditional_routes(self):
        original, others = self.ci_sources(), self.other_sources()
        new = 'name: lint\non: {on}\njobs:\n  lint:\n    runs-on: {runner}\n    steps:\n      - run: "true"\n'
        for on, runner, refused in (
                ('[pull_request]', 'pf-linux-x64-16', True),
                ('\n  pull_request:\n', '\n      group: pineforge-ci-large', True),
                ('[push,\n  pull_request]', 'pf-linux-x64-16', True),
                ('>-\n  pull_request', 'macos-26-xlarge', True),
                ('[pull_request]', 'ubuntu-latest', True),
                ('[pull_request]', 'macos-26', True),
                ('pull_request_target', 'macos-26', True),
                ('pull_request_target', 'ubuntu-22.04-arm', True),
                ('[pull_request]', 'ubuntu-22.04-arm', True),
                ('[pull_request]', 'ubuntu-24.04-arm', True),
                # No dispatch-only exception, whether or not a fork can start it.
                ('\n  workflow_dispatch:\n', 'pf-linux-x64-16', True)):
            with self.subTest(on=on, runner=runner):
                findings = ci_workflow_findings(
                    *original, others=dict(others, **{'lint.yml': new.format(on=on, runner=runner)}))
                expected = POST_RUNNER if 'workflow_dispatch' in on else PR_RUNNER
                self.assertEqual(any(line.startswith(f'lint.yml job lint must run on {expected}')
                                     for line in findings), refused, findings)
        # A decoy on key inside a multi-line string is no exemption.
        decoy = ('name: "lint\non: push"\non:\n  pull_request:\njobs:\n  lint:\n'
                 '    runs-on: pf-linux-x64-16\n    steps:\n      - run: "true"\n')
        self.assertIn(f'lint.yml job lint must run on {PR_RUNNER}',
                      ci_workflow_findings(*original, others=dict(others, **{'lint.yml': decoy})))
        spot = new.format(on='[pull_request]', runner=PR_RUNNER)
        spot = spot.replace('    steps:\n', f"    env:\n      PF_CI_LABELS: '{PR_RUNNER}'\n    steps:\n")
        self.assertEqual(ci_workflow_findings(*original, others=dict(others, **{'lint.yml': spot})), [])
        mixed = spot.replace('on: [pull_request]', 'on: [pull_request, push, workflow_dispatch]', 1)
        self.assertIn('lint.yml must split pull_request and post-merge events into separate workflows',
                      ci_workflow_findings(*original, others=dict(others, **{'lint.yml': mixed})))
        for event in ('push', 'schedule', 'workflow_dispatch'):
            # An unregistered post job on the hosted x86 image is accepted; the retired
            # post-merge GKE label has no exact pin and is refused as GKE routing.
            hosted_post = new.format(on='[' + event + ']', runner=POST_RUNNER)
            self.assertNotIn('lint.yml job lint may use GKE routing only at its exact pinned job and label',
                             ci_workflow_findings(*original, others=dict(others, **{'lint.yml': hosted_post})))
            post = new.format(on='[' + event + ']', runner=GKE_2)
            self.assertIn('lint.yml job lint may use GKE routing only at its exact pinned job and label',
                          ci_workflow_findings(*original, others=dict(others, **{'lint.yml': post})))
        for on, condition in (('pull_request_target', ''),
                               ('[pull_request]', "    if: github.actor == 'dependabot[bot]'\n"),
                               ('[pull_request]', "    if: ${{ github.actor == 'dependabot[bot]' }}\n")):
            hosted = new.format(on=on, runner='ubuntu-latest')
            hosted = hosted.replace('  lint:\n', '  lint:\n' + condition)
            with self.subTest(hosted_event=on, condition=condition):
                findings = ci_workflow_findings(*original, others=dict(others, **{'lint.yml': hosted}))
                self.assertIn(f'lint.yml job lint must run on {PR_RUNNER}', findings)
                changed = hosted.replace('runs-on: ubuntu-latest', f'runs-on: {PR_RUNNER}', 1)
                changed = changed.replace('    steps:\n',
                                          f"    env:\n      PF_CI_LABELS: '{PR_RUNNER}'\n    steps:\n", 1)
                self.assertEqual(ci_workflow_findings(
                    *original, others=dict(others, **{'lint.yml': changed})), [])

    def test_credentials_require_hosted_runners_at_job_and_workflow_scope(self):
        original, others = self.ci_sources(), self.other_sources()
        base = ('name: deploy\non: workflow_dispatch\njobs:\n  deploy:\n'
                '    runs-on: ubuntu-24.04\n    steps:\n      - run: "true"\n')
        cases = (
            ('job secret', '', "    env:\n      API_KEY: ${{ secrets.DEPLOY_KEY }}\n"),
            ('bracket secret', '', "    env:\n      API_KEY: ${{ secrets['DEPLOY_KEY'] }}\n"),
            ('dynamic secret', '', '    env:\n      API_KEY: ${{ secrets[vars.KEY_NAME] }}\n'),
            ('workflow secret', 'env:\n  API_KEY: ${{ secrets.DEPLOY_KEY }}\n', ''),
            ('job OIDC', '', '    permissions:\n      id-token: write\n'),
            ('job flow OIDC', '', "    permissions: {'id-token': 'write', contents: read}\n"),
            ('workflow OIDC', 'permissions:\n  id-token: write\n', ''),
            ('workflow flow OIDC', 'permissions: {id-token: write}\n', ''),
            ('workflow OIDC despite override', 'permissions:\n  id-token: write\n',
             '    permissions: {id-token: none}\n'),
            ('all permissions', '', '    permissions: write-all\n'),
            ('environment name', '', '    environment: production\n'),
            ('environment mapping', '', '    environment:\n      name: production\n'),
            ('environment flow', '', '    environment: {name: production}\n'),
        )
        for reason, top, job in cases:
            hosted = base.replace('jobs:\n', top + 'jobs:\n', 1)
            hosted = in_job(hosted, 'deploy', '    steps:\n', job + '    steps:\n')
            with self.subTest(reason=reason, hosted=True):
                findings = ci_workflow_findings(*original, others=dict(others, **{'deploy.yml': hosted}))
                # The hosted x86 image is the required post-merge runner, so credentials on it
                # raise neither a routing nor a credential finding.
                self.assertNotIn(f'deploy.yml job deploy must run on {POST_RUNNER} for post-merge events',
                                 findings)
                self.assertNotIn('deploy.yml job deploy must keep production credentials on a hosted standard runner',
                                 findings)
            for runner in (LEGACY_PR_RUNNER, GKE_2, GKP_2, RELEASE_RUNNER):
                pool = in_job(hosted, 'deploy', '    runs-on: ubuntu-24.04\n',
                              f'    runs-on: {runner}\n')
                marker = f"      PF_CI_LABELS: '{runner}'\n"
                if '\n    env:\n' in _jobs(pool)['deploy']:
                    pool = in_job(pool, 'deploy', '\n    env:\n', '\n    env:\n' + marker)
                else:
                    pool = in_job(pool, 'deploy', '\n    steps:\n', '\n    env:\n' + marker + '    steps:\n')
                with self.subTest(reason=reason, pool=runner):
                    findings = ci_workflow_findings(*original, others=dict(others, **{'deploy.yml': pool}))
                    self.assertIn('deploy.yml job deploy must keep production credentials '
                                  'on a hosted standard runner', findings)

    def github_token_pool_workflow(self, reference):
        # The retired post-merge GKE label stands for a non-hosted pool: credentials are
        # refused there, so a GITHUB_TOKEN-only job can show it is never mistaken for one.
        return ('name: token\non: workflow_dispatch\npermissions:\n  contents: write\n'
                        'jobs:\n  token:\n'
                        f'    runs-on: {GKE_2}\n'
                        '    # secrets.DEPLOY_KEY, id-token: write, environment: production\n'
                        '    env:\n'
                        f"      PF_CI_LABELS: '{GKE_2}'\n"
                        f'      TOKEN: ${{{{ {reference} }}}}\n'
                        '    steps:\n      - run: "true"\n')

    def test_github_token_alone_and_credential_comments_keep_the_pool(self):
        self.maxDiff = None
        original, others = self.ci_sources(), self.other_sources()
        for reference in ('secrets.GITHUB_TOKEN', "secrets['GITHUB_TOKEN']"):
            workflow = self.github_token_pool_workflow(reference)
            with self.subTest(reference=reference):
                # An arbitrary token job is unregistered: it is refused by the exact-job pin
                # policy and the hosted-image requirement, never for credentials.
                findings = ci_workflow_findings(
                    *original, others=dict(others, **{'token.yml': workflow}))
                self.assertEqual(findings, [
                    f'token.yml job token must run on {POST_RUNNER} for post-merge events',
                    'token.yml job token may use GKE routing only at its exact pinned job and label',
                    f'token.yml job token must run on {POST_RUNNER}'])
                self.assertNotIn('token.yml job token must not expose credentials on GKE', findings)
                self.assertNotIn('token.yml job token must keep production credentials '
                                 'on a hosted standard runner', findings)
                # The same token job on the hosted x86 image raises no finding at all.
                self.assertEqual(ci_workflow_findings(
                    *original, others=dict(others, **{
                        'token.yml': workflow.replace(GKE_2, HOSTED_X86)})), [])
            with self.subTest(reference=reference, route='registered corpus job'):
                pinned = in_job(original[4], 'corpus-parity', '    env:\n',
                                '    # secrets.DEPLOY_KEY, id-token: write, environment: production\n'
                                '    env:\n' + f'      TOKEN: ${{{{ {reference} }}}}\n')
                self.assertNotEqual(pinned, original[4])
                self.assertEqual(ci_preflight._job_values(_jobs(pinned)['corpus-parity'], 'runs-on'),
                                 [HOSTED_X86])
                changed = [*original]
                changed[4] = pinned
                self.assertEqual(ci_workflow_findings(*changed, others=others), [])

    def test_wrong_github_token_classification_breaks_the_exact_positive_row(self):
        source = inspect.getsource(ci_preflight._holds_credentials)
        needle = "if match.group(1).upper() != 'GITHUB_TOKEN':"
        self.assertEqual(source.count(needle), 1)
        namespace = dict(vars(ci_preflight))
        exec(compile(source.replace(needle, needle.replace('GITHUB_TOKEN', 'GITHUB_TOKEN_WRONG'), 1),
                     '<github-token-misclassified-as-production>', 'exec'), namespace)
        result = unittest.TestResult()
        target_case = type(self)('test_github_token_alone_and_credential_comments_keep_the_pool')
        with mock.patch.object(ci_preflight, '_holds_credentials', namespace['_holds_credentials']):
            findings = ci_workflow_findings(
                *self.ci_sources(), others={**self.other_sources(),
                                           'token.yml': self.github_token_pool_workflow('secrets.GITHUB_TOKEN')})
            # The former assertIn still passes on this actual wrong classifier.
            self.assertIn('token.yml job token may use GKE routing only at its exact pinned job and label',
                          findings)
            self.assertIn('token.yml job token must not expose credentials on GKE', findings)
            target_case.run(result)
        self.assertEqual(result.testsRun, 1)
        self.assertEqual(result.errors, [])
        self.assertEqual(result.skipped, [])
        self.assertEqual(len(result.failures), 4)
        expected = (
            ({'reference': 'secrets.GITHUB_TOKEN'},
             'token.yml job token must not expose credentials on GKE'),
            ({'reference': 'secrets.GITHUB_TOKEN', 'route': 'registered corpus job'},
             'corpus-parity.yml job corpus-parity must not expose credentials '
             'on a pinned verification job'),
            ({'reference': "secrets['GITHUB_TOKEN']"}, None),
            ({'reference': "secrets['GITHUB_TOKEN']", 'route': 'registered corpus job'}, None),
        )
        # Every call reads release.yml's dotted token, including the bracket rows.
        # unittest may wrap this policy message into adjacent string literals.
        release_finding = (
            r"release\.yml job prebuilt must keep production credentials on a hosted"
            r"(?: | '\n-  ')standard runner")
        for (subtest, diagnostic), (params, gke_finding) in zip(result.failures, expected):
            self.assertIs(subtest.test_case, target_case)
            self.assertEqual(dict(subtest.params), params)
            self.assertIn('AssertionError: Lists differ:', diagnostic)
            self.assertRegex(diagnostic, release_finding)
            if gke_finding is None:
                self.assertNotIn('must not expose credentials on GKE', diagnostic)
            else:
                self.assertIn(gke_finding, diagnostic)

    def test_today_release_and_deployment_jobs_pass_only_on_their_pinned_routes(self):
        self.assertEqual(ci_preflight.runner_findings(self.light_workflows()), [])
        original, others = self.ci_sources(), self.other_sources()
        workflows = {'docs.yml': original[5], 'promote-baseline.yml': original[2],
                     'release.yml': others['release.yml']}
        self.assertEqual(ci_workflow_findings(*original, others=others), [])
        self.assertNotIn('PF_CI_LABELS', workflows['release.yml'])
        for name, jobs in (('docs.yml', ('build',)), ('promote-baseline.yml', ('promote-guard', 'promote')),
                           ('release.yml', ('release', 'prebuilt', 'notify-hub'))):
            for job in jobs:
                # The shipped release and notify-hub jobs are hosted; the prebuilt
                # matrix still contains the protected x86_64 artifact cell.
                before = HOSTED_MATRIX_RUNNER if job == 'prebuilt' else HOSTED_X86
                after = (PR_RUNNER if job == 'prebuilt' else
                         'ubuntu-latest' if name in ('docs.yml', 'promote-baseline.yml')
                         else HOSTED_ARM)
                pool = in_job(workflows[name], job, f'    runs-on: {before}\n',
                              f'    runs-on: {after}\n')
                findings = ci_preflight.runner_findings(dict(
                    {'ci.yml': original[0], **workflows}, **{name: pool}))
                finding = (f'{name} job {job} must run on ubuntu-24.04 (hosted)' if name == 'docs.yml' else
                           f'{name} job {job} must run on {HOSTED_X86}' if job == 'promote-guard' else
                           f'{name} job {job} must run on {HOSTED_X86} (hosted)' if job == 'promote' else
                           f'{name} job {job} must run on {RELEASE_RUNNER} (isolated release)'
                           if job in ('release', 'notify-hub') else
                           f'{name} job {job} must run on {before} (isolated release)')
                self.assertIn(finding, findings)
                marker = f"      PF_CI_LABELS: '{PR_RUNNER}'\n"
                # Anchor job keys: four spaces alone also match the tail of
                # a step-level env key, which would leave the job env empty.
                if '\n    env:\n' in _jobs(workflows[name])[job]:
                    hosted = in_job(workflows[name], job, '\n    env:\n', '\n    env:\n' + marker)
                else:
                    hosted = in_job(workflows[name], job, '\n    steps:\n',
                                    '\n    env:\n' + marker + '    steps:\n')
                env = ci_preflight._job_block(_jobs(hosted)[job], 'env')
                self.assertEqual(ci_preflight._job_values('\n'.join(env[1:]), 'PF_CI_LABELS'),
                                 [PR_RUNNER], f'{name} job {job} fixture must set job-level PF_CI_LABELS')
                findings = ci_preflight.runner_findings(dict(
                    {'ci.yml': original[0], **workflows}, **{name: hosted}))
                route = ('a hosted job' if name == 'docs.yml' else
                         'a pinned verification job' if job == 'promote-guard' else
                         'a hosted release job' if job in ('release', 'notify-hub') else
                         'an isolated release job')
                self.assertIn(f'{name} job {job} must not set PF_CI_LABELS on {route}', findings)

    def test_release_dry_run_never_reaches_the_hub_dispatch(self):
        # Owner, the 1.6.2 dry cut: the hub's receivers are disabled, so a
        # rehearsal that reached notify-hub would dispatch into nothing. The
        # job-level guard is the only thing between a dry run and that call.
        original, others = self.ci_sources(), self.other_sources()
        release = others['release.yml']
        self.assertEqual(ci_workflow_findings(*original, others=others), [])
        finding = ('release.yml job notify-hub must carry '
                   'if: ${{ !inputs.dry_run }} so a dry run dispatches nothing')
        self.assertEqual(ci_preflight._jobs(release)['notify-hub'].count(
            '    if: ${{ !inputs.dry_run }}\n'), 1)
        for after in ('', '    if: ${{ always() }}\n',
                      '    if: ${{ inputs.dry_run }}\n',
                      '    if: ${{ !inputs.dry_run || inputs.dry_run }}\n',
                      "    if: '!inputs.dry_run'\n"):
            with self.subTest(after=after):
                changed = in_job(release, 'notify-hub',
                                 '    if: ${{ !inputs.dry_run }}\n', after)
                findings = ci_workflow_findings(
                    *original, others=dict(others, **{'release.yml': changed}))
                self.assertIn(finding, findings)
        # The guard reads a declared input: dropping or retyping it must fail.
        declaration = 'release.yml must declare dry_run as a boolean dispatch input'
        for before, after in (('      dry_run:\n', '      dry_run_disabled:\n'),
                              ('        type: boolean\n', '        type: string\n'),
                              ('        type: boolean\n', '        type: choice\n')):
            with self.subTest(declaration=after):
                changed = in_job(release, None, before, after)
                findings = ci_workflow_findings(
                    *original, others=dict(others, **{'release.yml': changed}))
                self.assertIn(declaration, findings)

    def test_no_stage_runs_under_a_timeout_and_jobs_keep_the_platform_maximum(self):
        # Owner rule, 2026-10-12: no stage of this preflight is run under a
        # timeout of its own any more (its verifier-tests stage has taken
        # longer than the old 2400 s bound on slow hosts). Owner #827,
        # 2026-10-20, removed every job timeout declaration; GitHub's own
        # 6 h platform maximum is the only bound for jobs and their steps.
        self.assertFalse(hasattr(ci_preflight, 'STAGE_TIMEOUT_SECONDS'))
        source = (ROOT / 'scripts/ci_preflight.py').read_text()
        stage_call = re.search(r'result = subprocess\.run\(argv, cwd=source[^\n]*\)',
                               source).group()
        self.assertNotIn('timeout', stage_call)
        self.assertNotIn('TimeoutExpired', source)
        workflows = {name: (ROOT / '.github/workflows' / name).read_text()
                     for name in JOB_COMMANDS}
        self.assertEqual(ci_preflight.runner_findings(workflows), [])
        for workflow, jobs in JOB_COMMANDS.items():
            for job in jobs:
                with self.subTest(workflow=workflow, job=job):
                    body = _jobs(workflows[workflow])[job]
                    self.assertNotRegex(body, r'(?m)^\s*(?:-\s+)?[\'"]?timeout-minutes[\'"]?\s*:')
                # Exercise both job and step keys on every pinned job, including
                # a step whose first key is timeout-minutes and a quoted key.
                for before, after in (
                        ('    steps:\n', '    timeout-minutes: 360\n    steps:\n'),
                        ('    steps:\n', '    timeout-minutes: 30\n    steps:\n'),
                        ('    steps:\n', '    "timeout-minutes":\n    steps:\n'),
                        ('    steps:\n', '    steps:\n      - run: "true"\n        timeout-minutes: 360\n'),
                        ('    steps:\n', '    steps:\n      - run: "true"\n        timeout-minutes: 30\n'),
                        ('    steps:\n', '    steps:\n      - timeout-minutes: 360\n        run: "true"\n'),
                        ('    steps:\n', '    steps:\n      - run: "true"\n        "timeout-minutes":\n')):
                    with self.subTest(workflow=workflow, job=job, declaration=after):
                        changed = dict(workflows)
                        changed[workflow] = in_job(changed[workflow], job, before, after)
                        timeout = f'{workflow} job {job} must declare no timeout-minutes (owner #827)'
                        self.assertEqual(ci_preflight.runner_findings(changed), [timeout])

    def contract_stage(self, mutation, workflow_name='ci.yml'):
        """Run the ci-workflow-contract stage's argv in a copy of the tree."""
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        tree = Path(directory.name)
        # A Python row CTest runs beside this one writes its bytecode through
        # a temporary file that can vanish mid-copy: never copy bytecode.
        shutil.copytree(ROOT / 'scripts', tree / 'scripts',
                        ignore=shutil.ignore_patterns('__pycache__', '*.pyc'))
        shutil.copytree(ROOT / '.github/workflows', tree / '.github/workflows')
        shutil.copytree(ROOT / '.github/actions', tree / '.github/actions')
        shutil.copyfile(ROOT / CiFileLoading.IMAGE_PIN, tree / CiFileLoading.IMAGE_PIN)
        copy_registration_files(tree)
        if mutation:
            ci = tree / '.github/workflows' / workflow_name
            ci.write_text(in_job(ci.read_text(), *mutation))
        result = subprocess.run(
            [sys.executable, str(tree / 'scripts/ci_preflight.py'), '--check-ci-workflow'],
            cwd=tree, capture_output=True, text=True)
        return result.returncode, result.stdout + result.stderr

    def test_the_preflight_stage_fails_bad_spot_labels_or_paid_runners(self):
        code, output = self.contract_stage(None)
        self.assertEqual(code, 0, output)
        self.assertIn('runners and time limits OK', output)
        for name, mutation, finding in (
                ('gke-pr.yml', ('preflight', runner_declaration(HOSTED_X86), runner_declaration('ubuntu-latest')),
                 f'gke-pr.yml job preflight must run on {HOSTED_X86}'),
                ('gke-pr.yml', ('preflight', '    steps:\n',
                  '    environment: production\n    steps:\n'),
                 'gke-pr.yml job preflight must not expose credentials on a pinned verification job'),
                ('gke-pr.yml', ('preflight', runner_declaration(HOSTED_X86),
                  runner_declaration("${{ fromJSON('" + PR_RUNNER + "') || 'ubuntu-24.04' }}")),
                 f'gke-pr.yml job preflight must run on {HOSTED_X86}'),
                ('gke-pr.yml', ('preflight', runner_declaration(HOSTED_X86), runner_declaration(RELEASE_RUNNER)),
                 f'gke-pr.yml job preflight must run on {HOSTED_X86}'),
                ('gke-pr.yml', ('preflight', runner_declaration(HOSTED_X86), runner_declaration(GKP_2)),
                 f'gke-pr.yml job preflight must run on {HOSTED_X86}'),
                ('gke-pr.yml', ('preflight', runner_declaration(HOSTED_X86),
                                runner_declaration(json.dumps(
                                    ['self-hosted', json.loads(LEGACY_PR_RUNNER)[1], RETIRED_VM_LABELS[0]]))),
                 f'gke-pr.yml job preflight must run on {HOSTED_X86}'),
                ('ci-post.yml', ('sanitizers', runner_declaration(HOSTED_X86),
                                runner_declaration('["self-hosted","pf-gcp-small"]')),
                 f'ci-post.yml job sanitizers must run on {HOSTED_X86}'),
                ('ci-post.yml', ('sanitizers', runner_declaration(HOSTED_X86),
                                runner_declaration('pf-linux-x64-16')),
                 f'ci-post.yml job sanitizers must run on {HOSTED_X86}'),
                ('ci-post.yml', ('smoke-arm', runner_declaration(HOSTED_ARM),
                                '    runs-on: macos-26-xlarge\n'),
                 'ci-post.yml must not use larger-runner labels; use the GCP fleet or hosted exceptions'),
                ('ci-post.yml', ('smoke', '        build_type: [Release, Debug]\n',
                  '        build_type: [Release, Debug]\n        larger_runner: ubuntu-24.04\n'),
                 'ci-post.yml must not define a larger_runner key; use the GCP fleet or hosted exceptions')):
            with self.subTest(mutation=mutation):
                code, output = self.contract_stage(mutation, workflow_name=name)
                self.assertEqual(code, 1, output)
                self.assertIn(finding, output.splitlines())

    def run_preflight(self, commands, *, console=None):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        root = Path(directory.name)
        console = console if console is not None else io.StringIO()
        with contextlib.redirect_stdout(console), contextlib.redirect_stderr(console):
            code = run_checks(commands, root / 'logs', source=root)
        return code, json.loads((root / 'logs/preflight-summary.json').read_text()), root / 'logs'

    def assert_named_failures(self, console, failures, *, nonfailures=()):
        """Require per-stage exit summaries and a separate final ordered listing."""
        lines = console.splitlines()
        failure_lines = []
        for name, exit_code in failures:
            matches = [index for index, line in enumerate(lines)
                       if re.search(r'\bFAIL ' + re.escape(name) + r'\b', line)]
            self.assertTrue(matches, f'missing FAIL {name}\n{console}')
            index = matches[0]
            self.assertRegex(
                lines[index],
                r'(?i)\b(?:exit(?:[ _-]?(?:code|status))?|returncode|status|rc)\s*[:=]?\s*'
                + str(exit_code) + r'\b', console)
            self.assertEqual(re.findall(r'\bFAIL [\w-]+', lines[index]),
                             [f'FAIL {name}'], console)
            failure_lines.append(index)
        tail = lines[max(failure_lines) + 1:]
        summary_start = next((index for index, line in enumerate(tail)
                              if re.search(r'\b(?:fail(?:ed|ures)?|summary)\b',
                                           line, re.IGNORECASE)), None)
        self.assertIsNotNone(summary_start, f'missing final failure summary\n{console}')
        final_summary = '\n'.join(tail[summary_start:])
        names = [name for name, _ in failures]
        name_pattern = r'(?<![\w-])(?:' + '|'.join(
            re.escape(name) for name in [*names, *nonfailures]) + r')(?![\w-])'
        self.assertEqual(re.findall(name_pattern, final_summary), names, console)
        for name in nonfailures:
            self.assertNotRegex(console, r'\bFAIL ' + re.escape(name) + r'\b')

    def test_failure_keeps_exit_code_logs_and_runs_independent_checks(self):
        for findings, exit_code in ((['failure witness'], 7),
                                   (['missing anchor', 'stale symbol', 'wrong line'], 23)):
            with self.subTest(findings=findings, exit_code=exit_code):
                console = io.StringIO()
                commands = [
                    ('doc-anchors', [
                        sys.executable, '-c',
                        'import sys; findings = sys.argv[2:]; '
                        'sys.stdout.buffer.write(f"checked {len(findings)} anchors\\r\\n".encode()); '
                        'sys.stderr.buffer.write(("\\n".join(findings) + '
                        'f"\\n{len(findings)} broken anchors").encode() + b"\\xff"); '
                        'sys.exit(int(sys.argv[1]))',
                        str(exit_code), *findings]),
                    ('next', [sys.executable, '-c', 'print("next check ran")']),
                ]
                code, summary, logs = self.run_preflight(commands, console=console)
                self.assertEqual(code, 1)
                self.assertEqual(summary['status'], 'failed')
                self.assertEqual(summary['exitCode'], 1)
                self.assertEqual([s['name'] for s in summary['stages']], ['doc-anchors', 'next'])
                self.assertEqual([s['status'] for s in summary['stages']], ['failed', 'passed'])
                self.assertEqual([s['exitCode'] for s in summary['stages']], [exit_code, 0])
                expected = (f'checked {len(findings)} anchors\r\n'
                            + '\n'.join(findings)
                            + f'\n{len(findings)} broken anchors').encode() + b'\xff'
                self.assertEqual((logs / 'doc-anchors.log').read_bytes(), expected)
                self.assertIn('next check ran', (logs / 'next.log').read_text())
                output = console.getvalue()
                self.assertIn(expected.decode('utf-8', 'replace'), output)
                self.assertIn('next check ran', output)
                self.assert_named_failures(output, [('doc-anchors', exit_code)],
                                           nonfailures=['next'])
                self.assertLess(output.index('FAIL doc-anchors'),
                                output.index('ci_preflight: next:'), output)

    def test_preflight_stage_shards_every_test_with_cpu_cap_and_separate_logs(self):
        output = ROOT / 'build-ci-preflight'
        for cpus, expected in ((1, 1), (2, 2), (8, 8), (16, 8), (64, 8)):
            with self.subTest(cpus=cpus), \
                    mock.patch.object(os, 'sched_getaffinity', create=True,
                                      return_value=set(range(cpus))), \
                    mock.patch.object(os, 'cpu_count', return_value=64):
                for tier in ('fast', 'all'):
                    argv = {entry[0]: entry[1] for entry in check_commands(
                        ROOT, output, env={'GITHUB_EVENT_NAME': 'pull_request'}, tier=tier)
                    }['preflight-tests']
                    self.assertEqual(argv, [
                        sys.executable, str(ROOT / 'scripts/ci_run_unittest_shards.py'),
                        str(ROOT / 'scripts/test_ci_preflight.py'),
                        '--shards', str(expected),
                        '--log-dir', str(output / 'preflight-tests-shards'),
                    ])
        with mock.patch.object(os, 'sched_getaffinity', create=True,
                               side_effect=OSError('affinity unavailable')), \
                mock.patch.object(os, 'cpu_count', return_value=None):
            argv = {entry[0]: entry[1] for entry in check_commands(ROOT)}['preflight-tests']
            self.assertEqual(argv[argv.index('--shards') + 1], '1')

    def test_preflight_shard_failure_fails_its_stage_and_names_test_and_shard(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        root = Path(directory.name)
        module = root / 'preflight_failure_witness.py'
        module.write_text(
            'from pathlib import Path\n'
            'import tempfile\n'
            'import unittest\n'
            'class Witness(unittest.TestCase):\n'
            '    def test_failure(self):\n'
            '        self.fail("preflight shard failure witness")\n'
            '    def test_success(self):\n'
            '        self.assertTrue(Path(tempfile.gettempdir()).is_dir())\n'
            'if __name__ == "__main__":\n'
            '    unittest.main()\n')
        output = root / 'logs'
        with mock.patch.object(os, 'sched_getaffinity', create=True,
                               return_value={0, 1}):
            argv = list({entry[0]: entry[1] for entry in check_commands(
                ROOT, output)}['preflight-tests'])
        index = next(index for index, arg in enumerate(argv)
                     if Path(arg).name == 'test_ci_preflight.py')
        argv[index] = str(module)
        with contextlib.redirect_stdout(io.StringIO()):
            code = run_checks([('preflight-tests', argv)], output, source=root)
        summary = json.loads((output / 'preflight-summary.json').read_text())
        self.assertEqual(code, 1)
        self.assertEqual(summary['status'], 'failed')
        self.assertEqual([(stage['name'], stage['status'], stage['exitCode'])
                          for stage in summary['stages']], [('preflight-tests', 'failed', 1)])
        log = (output / 'preflight-tests.log').read_text()
        self.assertIn('shard 1/2: FAILED', log)
        self.assertIn('preflight_failure_witness.Witness.test_failure', log)
        self.assertIn('preflight shard failure witness', log)
        shard_logs = sorted((output / 'preflight-tests-shards').glob('shard-*.log'))
        self.assertEqual([path.name for path in shard_logs], ['shard-01.log', 'shard-02.log'])
        self.assertIn('Ran 1 test', shard_logs[0].read_text())
        self.assertIn('Ran 1 test', shard_logs[1].read_text())

    def test_only_audited_stages_opt_into_the_parallel_group(self):
        expected = {
            'preflight-tests', 'cr150-source-gate-tests', 'runner-allowlist',
            'rng-draw-order', 'rng-draw-order-tests', 'native-c-surface-tests',
            'selected-window-ownership-tests', 'release-gate-tests', 'prebuilt-bookworm-tests',
            'run-failure-diff-tests', 'design-inventory', 'design-inventory-tests',
            'doc-anchors', 'doc-anchors-tests', 'doc-lint', 'doc-lint-tests',
            'kernel-seam-rows', 'kernel-seam-rows-tests', 'rerun-preempted-tests',
            'weak-strategy-names', 'weak-strategy-names-tests',
            'kernel-registrations', 'kernel-registrations-tests',
        }
        for platform in ('linux', 'darwin', 'win32'):
            with mock.patch.object(ci_preflight.sys, 'platform', platform):
                expected_platform = (expected if platform == 'linux'
                                     else expected - {'prebuilt-bookworm-tests'})
                for tier in ('all', 'fast'):
                    plan = check_commands(ROOT, env={}, tier=tier)
                    self.assertEqual({entry[0] for entry in plan
                                      if getattr(entry, 'parallel', False)}, expected_platform)
                    self.assertTrue(all(len(entry) == 2 for entry in plan))
        self.assertFalse(any(getattr(entry, 'parallel', False)
                             for entry in check_commands(ROOT, tier='slow')))
        self.assertEqual({entry[0] for entry in check_commands(ROOT, tier='github-only')
                          if getattr(entry, 'parallel', False)}, {'runner-allowlist'})

    def test_parallel_failure_crash_and_serial_default_keep_logs_and_declared_order(self):
        caller = threading.get_ident()
        actual_run = subprocess.run
        crash_finished = threading.Event()
        lock = threading.Lock()
        threads, environments, completed, active, serial_overlap = {}, {}, [], set(), []
        failure_name, crash_name = 'source-guard-broker-hash', 'doc-lint'
        commands = [
            ParallelCommand((failure_name, [sys.executable, '-c',
                                           'import sys; print("failed work"); sys.exit(7)'])),
            ('unknown', [sys.executable, '-c', 'print("serial work")']),
            ParallelCommand((crash_name, [sys.executable, '-c',
                                         'raise RuntimeError("parallel crash witness")'])),
            ParallelCommand(('next', [sys.executable, '-c', 'print("next work")'])),
        ]
        names = {tuple(entry[1]): entry[0] for entry in commands}

        def observe(argv, **kwargs):
            name = names[tuple(argv)]
            worker = threading.get_ident()
            with lock:
                threads[name] = worker
                environments[name] = kwargs.get('env')
                if name == 'unknown':
                    serial_overlap.extend(active)
                active.add(name)
            try:
                result = actual_run(argv, **kwargs)
                # Hold the first real result until another worker finishes.
                # Main's serial runner never waits here: its red is an
                # assertion about execution, rather than a hung setup.
                if name == failure_name and worker != caller:
                    crash_finished.wait()
                with lock:
                    completed.append(name)
                return result
            finally:
                with lock:
                    active.remove(name)
                if name == crash_name:
                    crash_finished.set()

        def pool_for_two(*args, **kwargs):
            self.assertEqual(kwargs, {'max_workers': 2})
            return ThreadPoolExecutor(*args, **kwargs)

        console = io.StringIO()
        with mock.patch.object(os, 'sched_getaffinity', create=True, return_value={0, 1}), \
                mock.patch.object(ci_preflight, 'ThreadPoolExecutor', create=True,
                                  side_effect=pool_for_two), \
                mock.patch.object(ci_preflight.subprocess, 'run', side_effect=observe):
            code, summary, logs = self.run_preflight(commands, console=console)
        self.assertEqual(code, 1)
        self.assertEqual(summary['status'], 'failed')
        self.assertEqual([stage['name'] for stage in summary['stages']],
                         [entry[0] for entry in commands])
        self.assertEqual([stage['exitCode'] for stage in summary['stages']], [7, 0, 1, 0])
        self.assertEqual([stage['status'] for stage in summary['stages']],
                         ['failed', 'passed', 'failed', 'passed'])
        self.assertEqual(threads['unknown'], caller)
        self.assertIsNone(environments['unknown'])
        self.assertEqual(serial_overlap, [])
        for name in (failure_name, crash_name, 'next'):
            self.assertNotEqual(threads[name], caller, name)
            self.assertEqual(environments[name]['PYTHONDONTWRITEBYTECODE'], '1')
        self.assertLess(completed.index(crash_name), completed.index(failure_name))
        for name, witness in ((failure_name, 'failed work'), ('unknown', 'serial work'),
                              (crash_name, 'RuntimeError: parallel crash witness'),
                              ('next', 'next work')):
            self.assertIn(witness, (logs / f'{name}.log').read_text())
        for stage in summary['stages']:
            self.assertEqual(set(stage), {'name', 'argv', 'status', 'exitCode', 'advisory',
                                         'log', 'startedAt', 'seconds'})
            self.assertIs(stage['advisory'], False)
            self.assertIsInstance(stage['seconds'], float)
        self.assert_named_failures(console.getvalue(),
                                   [(failure_name, 7), (crash_name, 1)],
                                   nonfailures=['unknown', 'next'])

    def test_parallel_pool_sizes_to_affinity_with_a_four_worker_cap(self):
        commands = [ParallelCommand((name, [sys.executable, '-c', 'print("pool work")']))
                    for name in ('one', 'two')]
        for cpus, expected in ((1, 1), (3, 3), (16, 4)):
            with self.subTest(cpus=cpus), \
                    mock.patch.object(os, 'sched_getaffinity', create=True,
                                      return_value=set(range(cpus))), \
                    mock.patch.object(os, 'cpu_count', return_value=64), \
                    mock.patch.object(ci_preflight, 'ThreadPoolExecutor', create=True,
                                      wraps=ThreadPoolExecutor) as pool:
                code, summary, _ = self.run_preflight(commands)
                self.assertEqual(code, 0)
                self.assertEqual([stage['status'] for stage in summary['stages']],
                                 ['passed', 'passed'])
                pool.assert_called_once_with(max_workers=expected)

    def test_missing_tool_is_a_failure(self):
        console = io.StringIO()
        command = ['/nonexistent/pineforge-ci-tool']
        code, summary, logs = self.run_preflight([('missing', command)], console=console)
        self.assertEqual(code, 1)
        self.assertEqual(summary['status'], 'failed')
        self.assertEqual(summary['stages'][0]['status'], 'failed')
        self.assertEqual(summary['stages'][0]['exitCode'], 127)
        self.assertEqual(summary['stages'][0]['argv'], command)
        self.assertEqual(summary['stages'][0]['log'], 'missing.log')
        log = (logs / 'missing.log').read_bytes()
        self.assertIn(command[0].encode(), log)
        self.assertIn(log.decode('utf-8', 'replace'), console.getvalue())
        self.assert_named_failures(console.getvalue(), [('missing', 127)])

    def guard_witness(self) -> list:
        """A stage that prints the pinned skip literal and exits 77."""
        return [sys.executable, '-c',
                'import sys; print(sys.argv[1]); sys.exit(77)',
                'SKIP private fixtures not present: tests/fixtures/native_cpp_abi/host-f736676/manifest.json']

    def test_a_guard_skip_is_a_skip_only_without_the_overlay(self):
        # R2-F3 (F7): the skip branch. Absent the overlay, exit 77 with the
        # pinned literal is a named skip; with PINEFORGE_PRIVATE_FIXTURES set
        # the same output is a failure, because the input the guard names is in
        # the tree then.
        # Each half states the variable itself: the job's own environment (the
        # overlay jobs export PINEFORGE_PRIVATE_FIXTURES) must not decide which
        # world this control asserts.
        name = 'source-guard-native-versions'
        skipped_console = io.StringIO()
        with mock.patch.dict(os.environ) as own_env:
            own_env.pop('PINEFORGE_PRIVATE_FIXTURES', None)
            code, summary, logs = self.run_preflight([(name, self.guard_witness())],
                                                     console=skipped_console)
        self.assertEqual(code, 0)
        self.assertEqual(summary['stages'][0]['status'], 'skipped')
        self.assertEqual(summary['stages'][0]['exitCode'], 77)
        # The stage's log keeps the guard's own output, literal included.
        self.assertIn('SKIP private fixtures not present:',
                      (logs / f'{name}.log').read_text())
        self.assertNotRegex(skipped_console.getvalue(), r'\bFAIL\b')
        failed_console = io.StringIO()
        with mock.patch.dict(os.environ, {'PINEFORGE_PRIVATE_FIXTURES': '1'}):
            code, summary, _ = self.run_preflight([(name, self.guard_witness())],
                                                 console=failed_console)
        self.assertEqual(code, 1)
        self.assertEqual(summary['status'], 'failed')
        self.assertEqual(summary['stages'][0]['status'], 'failed')
        self.assertEqual(summary['stages'][0]['exitCode'], 77)
        self.assert_named_failures(failed_console.getvalue(), [(name, 77)])

    def test_a_bare_77_is_a_failure_in_both_worlds(self):
        # The literal is required: 77 alone is never a skip.
        name = 'source-guard-native-versions'
        bare = [sys.executable, '-c', 'import sys; sys.exit(77)']
        for flag in ('', '1'):
            with self.subTest(overlay=flag), \
                    mock.patch.dict(os.environ, {'PINEFORGE_PRIVATE_FIXTURES': flag}):
                console = io.StringIO()
                code, summary, logs = self.run_preflight([(name, bare)], console=console)
                self.assertEqual(code, 1)
                self.assertEqual(summary['status'], 'failed')
                self.assertEqual(summary['stages'][0]['status'], 'failed')
                self.assertEqual(summary['stages'][0]['exitCode'], 77)
                self.assertEqual(summary['stages'][0]['argv'], bare)
                self.assertEqual(summary['stages'][0]['log'], f'{name}.log')
                self.assertEqual((logs / f'{name}.log').read_bytes(), b'')
                self.assert_named_failures(console.getvalue(), [(name, 77)])

    def test_the_skip_literal_has_one_home(self):
        # R2-F7: the branch reads ci_verify's literal, not a second copy.
        self.assertIs(ci_preflight.PRIVATE_FIXTURE_SKIP_LITERAL,
                      ci_verify.PRIVATE_FIXTURE_SKIP_LITERAL)
        source = (ROOT / 'scripts' / 'ci_preflight.py').read_text()
        self.assertEqual(source.count('SKIP private fixtures not present: '), 0)

    def test_main_tip_notice_skips_only_the_named_history_stages(self):
        notice = ('NOT COMPARED: HEAD is the tip of main; '
                  'its commits were judged before the merge')

        def command(stdout, stderr, code):
            return [sys.executable, '-c',
                    'import sys; sys.stdout.write(sys.argv[1]); sys.stderr.write(sys.argv[2]); '
                    'sys.exit(int(sys.argv[3]))', stdout, stderr, str(code)]

        for stdout, stderr in ((notice + '\n', ''), ('checking history\n', notice + '\n')):
            with self.subTest(notice='recognized', stdout=stdout, stderr=stderr):
                console = io.StringIO()
                code, summary, logs = self.run_preflight(
                    [('abi-pin-guard', command(stdout, stderr, 77))], console=console)
                self.assertEqual(code, 0, console.getvalue())
                self.assertEqual([(s['name'], s['status'], s['exitCode']) for s in summary['stages']],
                                 [('abi-pin-guard', 'skipped', 77)])
                self.assertIn(notice, (logs / 'abi-pin-guard.log').read_text().splitlines())
                self.assertIn("ci_preflight: abi-pin-guard: skipped (exit 77, main's own tip "
                              "has nothing to compare)", console.getvalue().splitlines())
                self.assertIn('skipped: abi-pin-guard', console.getvalue().splitlines()[-1])

        private = 'SKIP private fixtures not present: tests/fixtures/private/witness.csv\n'
        for name, stdout, stderr, exit_code, advisory in (
                ('abi-pin-guard', '', '', 77, False),
                ('abi-pin-guard', 'prefix: ' + notice, '', 77, False),
                ('abi-pin-guard', '', notice + ' extra', 77, False),
                ('abi-pin-guard', notice[:12], notice[12:], 77, False),
                ('abi-pin-guard', private, '', 77, False),
                ('abi-pin-guard-tests', notice, '', 77, False),
                ('doc-anchors', private, notice, 77, False),
                ('doc-anchors', '', notice, 0, False),
                ('abi-pin-guard', notice, '', 0, False),
                ('abi-pin-guard', '', notice, 2, False),
                ('other', '', '', 77, True),
                ('other', '', notice, 77, True)):
            with self.subTest(stage=name, stdout=stdout, stderr=stderr, exit_code=exit_code,
                              advisory=advisory), \
                    mock.patch.dict(os.environ, {'PINEFORGE_PRIVATE_FIXTURES': ''}):
                console = io.StringIO()
                code, summary, _ = self.run_preflight(
                    [(name, command(stdout, stderr, exit_code), advisory)], console=console)
                self.assertEqual(code, 1, console.getvalue())
                self.assertEqual(summary['status'], 'failed')
                self.assertEqual([(s['status'], s['exitCode']) for s in summary['stages']],
                                 [('failed', exit_code)])
                self.assert_named_failures(console.getvalue(), [(name, exit_code)])

    def _history_guard_repo(self, *, with_main_and_commit=False):
        """A minimal git repo holding the real abi-pin-guard script and the module it imports."""
        directory = tempfile.TemporaryDirectory(prefix='pineforge-preflight-not-compared-')
        self.addCleanup(directory.cleanup)
        repo = Path(directory.name) / 'repo'
        repo.mkdir()
        for rel, text in (
                ('include/pineforge/pineforge.h',
                 '#define PF_ABI_VERSION 1\n#define PF_STREAM_ENGINE_LAYOUT_VERSION 1u\n'),
                ('src/c_abi.cpp', '/* abi pins fixture */\n'),
                ('include/pineforge/native_host.hpp', 'class NativeStrategyHost {};\n'),
                ('src/native_execution_consumer.hpp', 'class NativeExecutionConsumer {};\n'),
                ('tests/stream_engine_layout_pins.inc',
                 'PF_STREAM_LAYOUT_STAMP(1u)\nPF_STREAM_LAYOUT_SIZE(BacktestEngine, 8)\n'),
                ('README.md',
                 '# Preflight fixture\n\n'
                 'This published documentation sentence stays unchanged across the test range.\n')):
            target = repo / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(text, encoding='utf-8')
        (repo / 'scripts').mkdir(parents=True, exist_ok=True)
        for script in ('scripts/check_abi_pin_guard.py', 'scripts/git_main_base.py'):
            shutil.copyfile(ROOT / script, repo / script)

        def git(*args):
            env = {k: v for k, v in os.environ.items() if not k.startswith('GIT_')}
            result = subprocess.run(
                ['git', '-C', str(repo), '-c', 'user.name=Test',
                 '-c', 'user.email=test@example.invalid', '-c', 'commit.gpgSign=false',
                 '-c', f'core.hooksPath={os.devnull}', '-c', 'advice.detachedHead=false', *args],
                capture_output=True, text=True, env=env)
            if result.returncode:
                raise AssertionError(f'git {" ".join(args)} failed: {result.stderr}')
            return result.stdout.strip()

        git('init', '-q', '--initial-branch=main')
        git('add', '-A')
        git('commit', '-q', '-m', 'Seed history guard fixture (#1)')
        base = git('rev-parse', 'HEAD')
        if with_main_and_commit:
            git('checkout', '-q', '-b', 'topic')
            (repo / 'NOTES.md').write_text('Harmless change outside guarded layouts.\n',
                                          encoding='utf-8')
            git('add', 'NOTES.md')
            git('commit', '-q', '-m', 'Add harmless notes file')
        else:
            git('checkout', '-q', '--detach')
            git('branch', '-q', '-D', 'main')
        return repo, base

    def _run_preflight_in_repo(self, repo, commands, *, env=None):
        output = repo.parent / f'logs-{len(list(repo.parent.iterdir()))}'
        console = io.StringIO()
        clean = {k: v for k, v in os.environ.items()
                 if not k.startswith('GIT_')
                 and k not in ('GITHUB_EVENT_NAME', 'GITHUB_EVENT_PATH',
                               'PINEFORGE_DOC_REVERT_BASE')}
        if env:
            clean.update(env)
        with mock.patch.dict(os.environ, clean, clear=True), \
                contextlib.redirect_stdout(console), contextlib.redirect_stderr(console):
            code = run_checks(commands, output, source=repo)
        return code, json.loads((output / 'preflight-summary.json').read_text()), console.getvalue()

    def test_not_compared_stages_named_apart_with_reasons_and_nonzero_exit(self):
        repo, _ = self._history_guard_repo(with_main_and_commit=False)
        plan = {entry[0]: entry for entry in check_commands(repo)}
        commands = [plan['abi-pin-guard']]
        code, summary, output = self._run_preflight_in_repo(repo, commands)
        abi_reason = ('no pull request or push event, no PINEFORGE_DOC_REVERT_BASE '
                      'and no main ref: the range cannot be established')
        expected = [
            ('abi-pin-guard', 'not_compared', 2, abi_reason),
        ]
        self.assertEqual(code, 1, output)
        self.assertEqual(summary['status'], 'failed')
        self.assertEqual(summary['exitCode'], 1)
        self.assertEqual([(s['name'], s['status'], s['exitCode'], s.get('reason'))
                          for s in summary['stages']], expected)
        for name, _, _, reason in expected:
            self.assertIn(f'ci_preflight: NOT COMPARED {name}: exit 2 ({reason});', output)
            self.assertNotRegex(output, r'\bFAIL ' + re.escape(name) + r'\b')
        self.assertEqual(
            output.splitlines()[-1],
            'ci_preflight: summary: failed; 0 failed binding stage(s); '
            f'NOT COMPARED: abi-pin-guard ({abi_reason})')

    def test_true_failure_stays_under_failed_beside_not_compared_stages(self):
        repo, _ = self._history_guard_repo(with_main_and_commit=False)
        plan = {entry[0]: entry for entry in check_commands(repo)}
        commands = [
            ('doc-anchors', [sys.executable, '-c',
                             'import sys; print("broken anchor", file=sys.stderr); sys.exit(1)']),
            ('doc-lint', [sys.executable, '-c',
                          'import sys; print("doc_lint: NOT COMPARED: exit 1", file=sys.stderr); '
                          'sys.exit(1)']),
            ('design-inventory', [sys.executable, '-c',
                                  'import sys; print("usage error", file=sys.stderr); '
                                  'sys.exit(2)']),
            plan['abi-pin-guard'],
        ]
        code, summary, output = self._run_preflight_in_repo(repo, commands)
        abi_reason = ('no pull request or push event, no PINEFORGE_DOC_REVERT_BASE '
                      'and no main ref: the range cannot be established')
        self.assertEqual(code, 1, output)
        self.assertEqual(summary['status'], 'failed')
        self.assertEqual(summary['exitCode'], 1)
        self.assertEqual([(s['name'], s['status'], s['exitCode']) for s in summary['stages']], [
            ('doc-anchors', 'failed', 1),
            ('doc-lint', 'failed', 1),
            ('design-inventory', 'failed', 2),
            ('abi-pin-guard', 'not_compared', 2),
        ])
        for name, exit_code in (('doc-anchors', 1), ('doc-lint', 1), ('design-inventory', 2)):
            self.assertIn(f'ci_preflight: FAIL {name}: exit {exit_code};', output)
        for name, reason in (('abi-pin-guard', abi_reason),):
            self.assertIn(f'ci_preflight: NOT COMPARED {name}: exit 2 ({reason});', output)
            self.assertNotRegex(output, r'\bFAIL ' + re.escape(name) + r'\b')
        self.assertEqual(
            output.splitlines()[-1],
            'ci_preflight: summary: failed; 3 failed binding stage(s): '
            'doc-anchors, doc-lint, design-inventory; '
            f'NOT COMPARED: abi-pin-guard ({abi_reason})')

    def test_summary_and_exit_unchanged_with_main_ref_and_base(self):
        repo, base = self._history_guard_repo(with_main_and_commit=True)
        plan = {entry[0]: entry for entry in check_commands(repo)}
        commands = [plan['abi-pin-guard']]
        for label, env in (('main-ref', {}), ('main-ref-and-base', {'PINEFORGE_DOC_REVERT_BASE': base})):
            with self.subTest(case=label):
                code, summary, output = self._run_preflight_in_repo(repo, commands, env=env)
                self.assertEqual(code, 0, output)
                self.assertEqual(summary['status'], 'passed')
                self.assertEqual(summary['exitCode'], 0)
                self.assertEqual([(s['name'], s['status'], s['exitCode'])
                                  for s in summary['stages']], [
                    ('abi-pin-guard', 'passed', 0),
                ])
                self.assertEqual(output.splitlines()[-1],
                                 'ci_preflight: summary: passed; 0 failed binding stage(s)')
                self.assertNotIn('NOT COMPARED', output)
                self.assertNotRegex(output, r'\bFAIL\b')

    def test_empty_check_plan_cannot_pass(self):
        code, summary, _ = self.run_preflight([])
        self.assertEqual(code, 1)
        self.assertEqual(summary['status'], 'failed')
        self.assertEqual(summary['exitCode'], 1)
        self.assertEqual(summary['stages'], [])

    def test_advisory_failure_is_reported_without_failing_the_run(self):
        # R5 L14-A: the documentation guards report today's drift until the
        # page-rewriting lanes land. Reported, logged, and not binding.
        console = io.StringIO()
        code, summary, logs = self.run_preflight([
            ('docs', [sys.executable, '-c', 'import sys; print("drift"); sys.exit(1)'], True),
            ('next', [sys.executable, '-c', 'print("next check ran")']),
        ], console=console)
        self.assertEqual(code, 0)
        self.assertEqual(summary['status'], 'passed')
        self.assertEqual(summary['stages'][0]['status'], 'reported')
        self.assertEqual(summary['stages'][0]['exitCode'], 1)
        self.assertIn('drift', (logs / 'docs.log').read_text())
        self.assertIn('drift', console.getvalue())
        self.assertIn('next check ran', console.getvalue())
        self.assertNotRegex(console.getvalue(), r'\bFAIL\b')

    def test_every_documentation_stage_is_binding(self):
        # R5 int12: the page lanes landed, so the guards and their self-tests
        # are ordinary fail-closed stages and --strict-docs is gone. A stage
        # declares advisory by carrying a third element; none of these may.
        plan = {entry[0]: entry for entry in check_commands(Path('/src'))}
        for name in ('doc-anchors', 'doc-lint', 'doc-anchors-tests', 'doc-lint-tests',
                     'doc-pine-coverage', 'design-inventory', 'design-inventory-tests',
                     'public-role-words', 'public-role-words-tests',
                     'public-text-added', 'public-text-added-tests',
                     'kernel-seam-rows', 'kernel-seam-rows-tests',
                     'run-json-harness-tests'):
            self.assertIn(name, plan)
            self.assertEqual(len(plan[name]), 2, name)

    def test_the_harness_tests_run_every_file_under_pytest(self):
        # docker/run_json_*_test.py need pytest: every one, found when the plan
        # is built, with nothing written into the checkout.
        argv = {entry[0]: entry[1] for entry in check_commands(ROOT)}['run-json-harness-tests']
        self.assertIn(str(ROOT / 'tests/test_runner_symbol_metadata_image.py'), argv)
        prefix = [sys.executable, '-B', '-m', 'pytest', '-q', '-rs', '-p',
                  'no:cacheprovider', '--rootdir']
        self.assertEqual(argv[:len(prefix) + 1], [*prefix, str(ROOT)])
        tests = sorted(str(path) for path in (ROOT / 'docker').glob('run_json_*_test.py'))
        self.assertGreaterEqual(len(tests), 4)
        self.assertEqual(argv[len(prefix) + 1:],
                         [*tests, str(ROOT / 'tests/test_runner_symbol_metadata_image.py')])
        # A tree without them names the pattern, which pytest refuses: the stage
        # never falls back to collecting the whole tree.
        argv = {entry[0]: entry[1]
                for entry in check_commands(Path('/nonexistent-pineforge-src'))}[
                    'run-json-harness-tests']
        self.assertEqual(argv[len(prefix) + 1:], ['/nonexistent-pineforge-src/docker/run_json_*_test.py'])

    def test_release_gate_and_rerun_tests_remain_binding(self):
        self.assertEqual(ci_workflow_findings(*self.ci_sources(), others=self.other_sources()), [])
        for tier in ('all', 'fast'):
            plan = {entry[0]: entry for entry in check_commands(ROOT, tier=tier)}
            self.assertEqual(plan['release-gate-tests'], (
                'release-gate-tests', [sys.executable, str(ROOT / 'scripts/test_ci_release_gate.py')]))
            self.assertEqual(plan['rerun-preempted-tests'], (
                'rerun-preempted-tests',
                [sys.executable, str(ROOT / 'scripts/test_ci_rerun_preempted.py')]))

    def test_release_bump_publication_mutations_refuse(self):
        original, others = self.ci_sources(), self.other_sources()
        release = others['release.yml']
        finding = ('release.yml must keep the exact two-file release bump writer, '
                   'commit and atomic push')
        for before, after in (
                ('git add VERSION docker/run_failure_codes_diff.json',
                 'git add VERSION docker/run_failure_codes_diff.json README.md'),
                ('git add VERSION docker/run_failure_codes_diff.json', 'git add -A'),
                ('cp "${RESET}" docker/run_failure_codes_diff.json',
                 'cp "${RESET}" docker/run_failure_codes.json'),
                ("printf '%s\\n' \"${NEXT}\" > VERSION",
                 "printf '%s\\n' \"${NEXT}\" > VERSION\n          chmod +x VERSION"),
                ('git commit -m "chore(release): ${TAG}"',
                 'git commit --amend -m "chore(release): ${TAG}"'),
                ('git push --atomic origin HEAD "${TAG}"', 'git push origin HEAD "${TAG}"')):
            with self.subTest(after=after):
                changed = in_step(release, 'release', 'Write bumped VERSION, commit, tag, push',
                                  before, after)
                self.assertNotEqual(changed, release)
                self.assertIn(finding, ci_workflow_findings(
                    *original, others={**others, 'release.yml': changed}))

    def test_release_bump_app_token_mutations_refuse(self):
        original, others = self.ci_sources(), self.other_sources()
        release = others['release.yml']
        for name, before, after in (
                ('Checkout (full history)', 'token: ${{ steps.app.outputs.token }}',
                 'token: ${{ github.token }}'),
                ('Mint org App token', '        id: app', '        id: another-app'),
                ('Mint org App token', 'app-id: ${{ secrets.PINEFORGE_APP_ID }}',
                 'app-id: ${{ secrets.OTHER_APP_ID }}')):
            with self.subTest(name=name, after=after):
                changed = in_step(release, 'release', name, before, after)
                self.assertNotEqual(changed, release)
                self.assertIn('release.yml bump push must use the release App installation token',
                              ci_workflow_findings(
                                  *original, others={**others, 'release.yml': changed}))

    def test_release_ruleset_reader_token_and_invocation_mutations_refuse(self):
        original, others = self.ci_sources(), self.other_sources()
        release = others['release.yml']
        gate_name = 'Refuse unless pineforge/verify and pineforge/parity are green'
        for before, after in (
                ('GH_TOKEN: ${{ steps.app.outputs.token }}', 'GH_TOKEN: ${{ github.token }}'),
                ('        id: gate', '        id: gate\n        if: inputs.dry_run'),
                ('python3 scripts/ci_release_gate.py gate', 'echo release gate green'),
                ('--ref "${GITHUB_REF}"', '--ref "${GITHUB_REF}" || true'),
                ('        run: |', '        continue-on-error: true\n        run: |')):
            with self.subTest(after=after):
                changed = in_step(release, 'release', gate_name, before, after)
                self.assertNotEqual(changed, release)
                self.assertIn('release.yml must keep the unconditional release gate '
                              'with its release App token '
                              'for the App-only main pull_request barrier',
                              ci_workflow_findings(
                                  *original, others={**others, 'release.yml': changed}))

    def test_release_ruleset_probe_workflow_is_installed_and_pinned(self):
        path = ROOT / '.github/workflows/release-ruleset-probe.yml'
        self.assertTrue(path.is_file(), 'the dispatch-only ruleset probe workflow is missing')
        self.assertEqual(ci_preflight._code(path.read_text()),
                         ci_preflight._code(RULESETS_PROBE_WORKFLOW))
        self.assertEqual(ci_preflight.RELEASE_JOB_RUNNERS.get(path.name),
                         {'probe': HOSTED_X86})
        self.assertEqual(ci_preflight.HOSTED_JOB_RUNNERS.get(path.name), {'authz': HOSTED_X86})
        probe_app = ci_preflight._step_named(ci_preflight._steps(_jobs(path.read_text())['probe']),
                                             '      - name: Mint org App token')
        release_app = ci_preflight._step_named(
            ci_preflight._steps(_jobs(self.other_sources()['release.yml'])['release']),
            '      - name: Mint org App token')
        self.assertEqual(probe_app, release_app, 'the mint steps must stay byte-identical')
        self.assertEqual(ci_workflow_findings(*self.ci_sources(), others=self.other_sources()), [])

    def test_release_ruleset_probe_post_fleet_is_accepted(self):
        workflows = {'release-ruleset-probe.yml': RULESETS_PROBE_WORKFLOW}
        self.assertEqual(ci_preflight.runner_findings(workflows), [])
        self.assertEqual(ci_preflight.release_rulesets_probe_workflow_findings(
            RULESETS_PROBE_WORKFLOW, self.other_sources()['release.yml']), [])

    def test_probe_refuses_bad_runners(self):
        original, others = self.ci_sources(), self.other_sources()
        finding = (f'release-ruleset-probe.yml job probe must run on {HOSTED_X86} '
                   '(hosted)')
        for runner in (GKE_2, LEGACY_PR_RUNNER, GKP_2, GKP_4, GKP_OD_4, PREBUILT_RUNNER,
                       'ubuntu-latest', 'ubuntu-22.04', HOSTED_ARM):
            with self.subTest(runner=runner):
                changed = in_job(RULESETS_PROBE_WORKFLOW, 'probe',
                                 f'    runs-on: {HOSTED_X86}\n',
                                 f'    runs-on: {runner}\n')
                self.assertNotEqual(changed, RULESETS_PROBE_WORKFLOW)
                self.assertIn(finding, ci_preflight.runner_findings(
                    {'release-ruleset-probe.yml': changed}))
                self.assertIn(finding, ci_workflow_findings(
                    *original, others={**others, 'release-ruleset-probe.yml': changed}))
                self.assertIn(RULESETS_PROBE_FINDING,
                              ci_preflight.release_rulesets_probe_workflow_findings(
                                  changed, others['release.yml']))

    def test_release_ruleset_probe_main_ref_guard_precedes_credentials(self):
        marker = '      - name: Refuse a dispatch ref other than main'
        for workflow in (
                (ROOT / '.github/workflows/release-ruleset-probe.yml').read_text(),
                ci_preflight.RELEASE_RULESETS_PROBE_WORKFLOW,
                RULESETS_PROBE_WORKFLOW):
            with self.subTest(workflow=workflow):
                steps = ci_preflight._steps(_jobs(workflow)['probe'])
                self.assertEqual(steps[0].splitlines()[0], marker)
                self.assertEqual(ci_preflight._step_values(steps[0], 'if'), [])
                self.assertEqual(ci_preflight._step_values(steps[0], 'continue-on-error'), [])
                self.assertEqual(ci_preflight._step_values(steps[0], 'env'),
                                 ['REF: ${{ github.ref }}'])
                self.assertNotIn('secrets.', steps[0])
                self.assertNotIn('token', steps[0])
                self.assertEqual(steps[1].splitlines()[0], '      - name: Mint org App token')
                self.assertEqual(steps[2].splitlines()[0], '      - name: Checkout')

    def test_release_ruleset_probe_topic_dispatch_stops_before_mint(self):
        workflow = (ROOT / '.github/workflows/release-ruleset-probe.yml').read_text()
        steps = ci_preflight._steps(_jobs(workflow)['probe'])
        mint = next(index for index, step in enumerate(steps)
                    if step.splitlines()[0] == '      - name: Mint org App token')
        prefix = []
        for step in steps[:mint]:
            self.assertEqual(ci_preflight._step_values(step, 'uses'), [])
            self.assertEqual(ci_preflight._step_values(step, 'if'), [])
            self.assertEqual(ci_preflight._step_values(step, 'continue-on-error'), [])
            self.assertEqual(ci_preflight._step_values(step, 'env'),
                             ['REF: ${{ github.ref }}'])
            name, = ci_preflight._step_values(step, 'name')
            prefix.append(job_script(workflow, 'probe', name))
        # Execute the real pre-mint shell; the echo marks reaching the action boundary.
        script = ''.join(prefix) + 'echo "mint step reached"\n'
        for ref, expected in (
                ('refs/heads/topic', 1), ('refs/tags/main', 1),
                ('refs/heads/main/topic', 1), ('refs/heads/Main', 1),
                ('', 1), ('refs/heads/main', 0)):
            with self.subTest(ref=ref), tempfile.TemporaryDirectory() as directory:
                summary = Path(directory) / 'summary'
                result = subprocess.run(
                    ['bash', '--noprofile', '--norc', '-eo', 'pipefail', '-c', script],
                    env={'PATH': os.environ.get('PATH', '/usr/bin:/bin'),
                         'REF': ref, 'GITHUB_STEP_SUMMARY': str(summary)},
                    capture_output=True, text=True)
                self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                self.assertEqual(result.stderr, '')
                if expected:
                    self.assertEqual(result.stdout, '::error title=rulesets-probe::'
                                     'release ruleset probe requires refs/heads/main\n')
                    self.assertEqual(summary.read_text(), 'rulesets-probe: REFUSED: '
                                     'release ruleset probe requires refs/heads/main\n')
                    self.assertNotIn('mint step reached', result.stdout)
                else:
                    self.assertEqual(result.stdout, 'mint step reached\n')
                    self.assertFalse(summary.exists())

    def test_release_ruleset_probe_main_ref_guard_mutations_refuse(self):
        original, others = self.ci_sources(), self.other_sources()
        steps = ci_preflight._steps(_jobs(RULESETS_PROBE_WORKFLOW)['probe'])
        guard, mint, checkout = (step + '\n' for step in steps[:3])
        no_guard = RULESETS_PROBE_WORKFLOW.replace(guard, '', 1)
        comparison = ('          [ "$REF" = refs/heads/main ] || fail '
                      '"release ruleset probe requires refs/heads/main"')
        guard_name = '      - name: Refuse a dispatch ref other than main\n'
        for name, before, after in (
                ('missing main ref guard', guard, ''),
                ('main ref guard after mint', guard + mint, mint + guard),
                ('main ref guard after checkout', guard + mint + checkout, mint + checkout + guard),
                ('dispatch input ref', '          REF: ${{ github.ref }}',
                 '          REF: ${{ github.event.inputs.ref }}'),
                ('head ref', '          REF: ${{ github.ref }}',
                 '          REF: ${{ github.head_ref }}'),
                ('different ref comparison', comparison,
                 comparison.replace('[ "$REF" = refs/heads/main ]', '[ "$REF" = refs/heads/topic ]')),
                ('prefix ref comparison', comparison,
                 comparison.replace('[ "$REF" = refs/heads/main ]', '[[ "$REF" == refs/heads/main* ]]')),
                ('masked main ref refusal', comparison,
                 '          [ "$REF" = refs/heads/main ] || true'),
                ('neutralized main ref exit', guard, guard.replace('exit 1; }', 'return 0; }')),
                ('main ref continue-on-error', guard_name,
                 guard_name + '        continue-on-error: true\n'),
                ('main ref if false', guard_name, guard_name + '        if: false\n'),
                ('main ref if always', guard_name, guard_name + '        if: ${{ always() }}\n'),
                ('main ref guard only in authz', RULESETS_PROBE_WORKFLOW,
                 in_job(no_guard, 'authz', '    steps:\n', '    steps:\n' + guard))):
            with self.subTest(invariant=name):
                self.assertEqual(RULESETS_PROBE_WORKFLOW.count(before), 1, name)
                changed = RULESETS_PROBE_WORKFLOW.replace(before, after, 1)
                self.assertNotEqual(changed, RULESETS_PROBE_WORKFLOW)
                direct = ci_preflight.release_rulesets_probe_workflow_findings(
                    changed, others['release.yml'])
                combined = ci_workflow_findings(
                    *original, others={**others, 'release-ruleset-probe.yml': changed})
                for findings in (direct, combined):
                    self.assertIn(RULESETS_PROBE_REF_FINDING, findings)
                    self.assertIn(RULESETS_PROBE_FINDING, findings)

    def test_release_ruleset_probe_comments_describe_the_actual_pin_scope(self):
        source = (ROOT / 'scripts/ci_preflight.py').read_text()
        workflow = (ROOT / '.github/workflows/release-ruleset-probe.yml').read_text()
        # Both jobs run on the hosted image, so the header comment no longer names a fleet.
        header = (
            '    # Preflight pins executable workflow lines after removing comment-only lines.\n')
        requirements = (
            (source,
             '# Scoped CI workflows bind this canon header byte for byte, including the\n'
             '# hosted runner line and comma spacing. The release probe pins executable lines.\n'),
            (source,
             '                # The probe workflow pin below compares nonblank lines after\n'
             '                # removing comment-only lines; the runner label is exact.\n'),
            (source, header),
            (RULESETS_PROBE_WORKFLOW, header),
            (workflow, header),
        )
        message = 'comments must describe the probe pin without claiming its header is bound'
        for text, required in requirements:
            self.assertIn(required, text, message)
            changed = text.replace(required, '', 1)
            self.assertNotEqual(changed, text)
            with self.assertRaisesRegex(AssertionError, message):
                self.assertIn(required, changed, message)

        changed = workflow.replace(header, '    # A different header comment.\n', 1)
        self.assertNotEqual(changed, workflow)
        self.assertEqual(ci_workflow_findings(
            *self.ci_sources(), others={**self.other_sources(),
                                       'release-ruleset-probe.yml': changed}), [])

    def test_release_ruleset_probe_refuses_the_original_unauthorized_workflow(self):
        # The concrete main input has neither authz nor needs/step guards.
        # Main's whole-workflow pin accepts it, so this is red for that omission.
        workflow = RULESETS_PROBE_WORKFLOW
        authz = '  authz:' + _jobs(workflow)['authz']
        self.assertEqual(workflow.count(authz), 1)
        unguarded = workflow.replace(authz, '', 1)
        unguarded = unguarded.replace('    needs: [authz]\n', '', 1)
        guard = "        if: ${{ needs.authz.result == 'success' }}\n"
        self.assertEqual(unguarded.count(guard), 2)
        unguarded = unguarded.replace(guard, '')
        self.assertEqual(list(_jobs(unguarded)), ['probe'])
        self.assertEqual(ci_preflight._needs(_jobs(unguarded)['probe']), [])
        self.assertIn(RULESETS_PROBE_FINDING, ci_workflow_findings(
            *self.ci_sources(), others={**self.other_sources(),
                                       'release-ruleset-probe.yml': unguarded}))

    def test_release_ruleset_probe_contract_accepts_only_the_requested_workflow(self):
        others = {**self.other_sources(), 'release-ruleset-probe.yml': RULESETS_PROBE_WORKFLOW}
        self.assertEqual(ci_workflow_findings(*self.ci_sources(), others=others), [])

    def test_release_ruleset_probe_workflow_mutations_refuse(self):
        original, others = self.ci_sources(), self.other_sources()
        self.assertEqual(ci_preflight.release_rulesets_probe_workflow_findings(
            RULESETS_PROBE_WORKFLOW, others['release.yml']), [])
        # Each row changes an independent invariant of the authorized dispatch
        # fixture and must reach the real whole-workflow contract.
        authz = '  authz:' + _jobs(RULESETS_PROBE_WORKFLOW)['authz']
        for name, before, after in (
                ('missing authz', authz, ''),
                ('missing needs', '    needs: [authz]\n', ''),
                ('disabled authz', '    name: authz\n', '    name: authz\n    if: false\n'),
                ('authz refusal',
                 'fail() { echo "::error title=authz::$1"; echo "authz: REFUSED: $1" >> "$GITHUB_STEP_SUMMARY"; exit 1; }',
                 'fail() { echo "::error title=authz::$1"; echo "authz: REFUSED: $1" >> "$GITHUB_STEP_SUMMARY"; :; }'),
                ('authz permissions', '    permissions: {}', '    permissions: {contents: read}'),
                # Both jobs run on the hosted image; each row anchors on its own job's keys.
                ('authz runner', '    runs-on: ubuntu-24.04\n    permissions: {}',
                 f'    runs-on: {GKE_2}\n    permissions: {{}}'),
                ('authz runner image', '    runs-on: ubuntu-24.04\n    permissions: {}',
                 '    runs-on: ubuntu-latest\n    permissions: {}'),
                ('checkout guard', '      - name: Checkout\n'
                 "        if: ${{ needs.authz.result == 'success' }}\n",
                 '      - name: Checkout\n'),
                ('probe guard', '      - name: Probe release ruleset barrier\n'
                 "        if: ${{ needs.authz.result == 'success' }}\n",
                 '      - name: Probe release ruleset barrier\n'),
                ('trigger', '  workflow_dispatch:', '  push:'),
                ('extra trigger', '  workflow_dispatch:', '  workflow_dispatch:\n  pull_request:'),
                ('inputs', '  workflow_dispatch:', '  workflow_dispatch:\n    inputs:\n      token:\n        type: string'),
                ('permissions', '  contents: read', '  contents: write'),
                ('extra scope', '  contents: read', '  contents: read\n  actions: read'),
                ('job permissions', '  probe:\n', '  probe:\n    permissions:\n      contents: write\n'),
                # Full runner lines exclude the routing comment's label mention.
                ('runner', '    runs-on: ubuntu-24.04\n    environment: release\n',
                 '    runs-on: ubuntu-latest\n    environment: release\n'),
                ('retired protected runner', '    runs-on: ubuntu-24.04\n    environment: release\n',
                 f'    runs-on: {GKP_2}\n    environment: release\n'),
                ('PR runner', '    runs-on: ubuntu-24.04\n    environment: release\n',
                 f'    runs-on: {LEGACY_PR_RUNNER}\n    environment: release\n'),
                ('app action', 'actions/create-github-app-token@d72941d797fd3113feb6b93fd0dec494b13a2547',
                 'actions/create-github-app-token@v2'),
                ('app output', '        id: app', '        id: other'),
                ('app id', 'secrets.PINEFORGE_APP_ID', 'secrets.OTHER_APP_ID'),
                ('private key', 'secrets.PINEFORGE_APP_PRIVATE_KEY', 'secrets.OTHER_PRIVATE_KEY'),
                ('owner', '${{ github.repository_owner }}', 'another-owner'),
                ('repository', 'repositories: pineforge-engine', 'repositories: other'),
                ('token permission set', '          repositories: pineforge-engine',
                 '          repositories: pineforge-engine\n          permission-administration: read'),
                ('token consumer', 'GH_TOKEN: ${{ steps.app.outputs.token }}',
                 'GH_TOKEN: ${{ github.token }}'),
                ('job token', '  probe:\n',
                 '  probe:\n    env:\n      GH_TOKEN: ${{ steps.app.outputs.token }}\n'),
                ('workflow token', 'jobs:', 'env:\n  GH_TOKEN: ${{ steps.app.outputs.token }}\n\njobs:'),
                ('checkout persistence', 'persist-credentials: false', 'persist-credentials: true'),
                ('checkout token', '          persist-credentials: false',
                 '          persist-credentials: false\n          token: ${{ steps.app.outputs.token }}'),
                ('another token consumer', '      - name: Checkout',
                 '      - run: echo "${GH_TOKEN}"\n'
                 '        env:\n          GH_TOKEN: ${{ steps.app.outputs.token }}\n'
                 '      - name: Checkout'),
                ('skip', '      - name: Probe release ruleset barrier\n'
                 "        if: ${{ needs.authz.result == 'success' }}",
                 '      - name: Probe release ruleset barrier\n        if: false'),
                ('ignore error', '        run: python3',
                 '        continue-on-error: true\n        run: python3'),
                ('subcommand', ' rulesets-probe --repo', ' gate --repo'),
                ('masked exit', '--repo "${GITHUB_REPOSITORY}"',
                 '--repo "${GITHUB_REPOSITORY}" || true'),
                ('extra command', '--repo "${GITHUB_REPOSITORY}"',
                 '--repo "${GITHUB_REPOSITORY}"; gh api repos/example/engine'),
                ('token logging', '        run: python3', '        run: echo "$GH_TOKEN"; python3')):
            with self.subTest(invariant=name):
                self.assertEqual(RULESETS_PROBE_WORKFLOW.count(before), 1, name)
                changed = RULESETS_PROBE_WORKFLOW.replace(before, after, 1)
                self.assertNotEqual(changed, RULESETS_PROBE_WORKFLOW)
                self.assertIn(RULESETS_PROBE_FINDING, ci_workflow_findings(
                    *original, others={**others, 'release-ruleset-probe.yml': changed}))

    def test_release_ruleset_probe_refuses_missing_workflow_or_different_release_token(self):
        original, others = self.ci_sources(), self.other_sources()
        missing = {name: body for name, body in others.items()
                   if name != 'release-ruleset-probe.yml'}
        self.assertIn(RULESETS_PROBE_FINDING, ci_workflow_findings(*original, others=missing))
        for before, after in (
                ('actions/create-github-app-token@d72941d797fd3113feb6b93fd0dec494b13a2547', 'actions/create-github-app-token@v2'),
                ('secrets.PINEFORGE_APP_ID', 'secrets.OTHER_APP_ID'),
                ('secrets.PINEFORGE_APP_PRIVATE_KEY', 'secrets.OTHER_PRIVATE_KEY'),
                ('          repositories: pineforge-engine',
                 '          repositories: pineforge-engine\n          permission-contents: read')):
            with self.subTest(release_token=after):
                changed = in_step(others['release.yml'], 'release', 'Mint org App token', before, after)
                self.assertIn(RULESETS_PROBE_FINDING, ci_workflow_findings(
                    *original, others={**others, 'release.yml': changed,
                                      'release-ruleset-probe.yml': RULESETS_PROBE_WORKFLOW}))

    def test_duplicate_test_name_stages_are_binding_and_pin_the_source_root(self):
        source = Path('/src')
        commands = check_commands(source)
        plan = {entry[0]: entry for entry in commands}
        tests = 'duplicate-test-names-tests'
        check = 'duplicate-test-names'
        self.assertEqual(plan[tests], (
            tests, [sys.executable, str(source / 'scripts/test_check_duplicate_test_names.py')],
        ))
        self.assertEqual(plan[check], (
            check, [sys.executable, str(source / 'scripts/check_duplicate_test_names.py'),
                    '--root', str(source)],
        ))
        names = [entry[0] for entry in commands]
        self.assertLess(names.index(tests), names.index(check))
        fast_names = {entry[0] for entry in check_commands(source, tier='fast')}
        self.assertTrue({tests, check} <= fast_names)

    def test_no_stage_is_advisory_today(self):
        for entry in check_commands(Path('/src')):
            self.assertFalse(len(entry) > 2 and entry[2], entry[0])

    def test_success_is_explicitly_only_preflight(self):
        console = io.StringIO()
        code, summary, _ = self.run_preflight([('ok', [sys.executable, '-c', 'pass'])],
                                             console=console)
        self.assertEqual(code, 0)
        self.assertEqual(summary['status'], 'passed')
        self.assertIn('full verification still required', summary['scope'])
        self.assertNotRegex(console.getvalue(), r'\bFAIL\b')

    def test_summary_and_stages_record_started_at_and_seconds_while_preserving_existing_keys(self):
        iso_utc_second = re.compile(r'^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z$')
        observer_cmd = [
            sys.executable, '-c',
            'import json, pathlib; '
            'p = pathlib.Path("logs/preflight-summary.json"); '
            'pathlib.Path("logs/mid-run.json").write_text(p.read_text())'
        ]
        code, summary, logs = self.run_preflight([
            ('first', [sys.executable, '-c', 'pass']),
            ('second', observer_cmd),
        ])
        self.assertEqual(code, 0)
        mid = json.loads((logs / 'mid-run.json').read_text())

        # Mid-run summary: top-level startedAt is present, top-level seconds is not yet written.
        self.assertEqual(set(mid.keys()),
                         {'schemaVersion', 'status', 'scope', 'stages', 'startedAt'})
        self.assertEqual(mid['schemaVersion'], 'pineforge-ci-preflight/v1')
        self.assertEqual(mid['status'], 'incomplete')
        self.assertEqual(mid['scope'],
                         'workflow and source checks only; full verification still required')
        self.assertIsInstance(mid['startedAt'], str)
        self.assertRegex(mid['startedAt'], iso_utc_second)
        self.assertEqual(len(mid['stages']), 2)

        # While the second stage is running, the first stage already has its finished seconds
        # and the second stage has startedAt set and seconds null.
        finished_first = mid['stages'][0]
        self.assertIsInstance(finished_first['startedAt'], str)
        self.assertRegex(finished_first['startedAt'], iso_utc_second)
        self.assertIsInstance(finished_first['seconds'], float)
        self.assertNotIsInstance(finished_first['seconds'], bool)
        self.assertGreaterEqual(finished_first['seconds'], 0.0)
        self.assertEqual(round(finished_first['seconds'], 3), finished_first['seconds'])

        running = mid['stages'][1]
        self.assertEqual(set(running.keys()),
                         {'name', 'argv', 'status', 'exitCode', 'advisory', 'log',
                          'startedAt', 'seconds'})
        self.assertEqual(running['name'], 'second')
        self.assertEqual(running['argv'], observer_cmd)
        self.assertEqual(running['status'], 'running')
        self.assertIsNone(running['exitCode'])
        self.assertIs(running['advisory'], False)
        self.assertEqual(running['log'], 'second.log')
        self.assertIsInstance(running['startedAt'], str)
        self.assertRegex(running['startedAt'], iso_utc_second)
        self.assertIsNone(running['seconds'])

        # Finished summary: top-level startedAt and seconds are present alongside existing keys.
        self.assertEqual(set(summary.keys()),
                         {'schemaVersion', 'status', 'scope', 'stages', 'exitCode',
                          'startedAt', 'seconds'})
        self.assertEqual(summary['schemaVersion'], 'pineforge-ci-preflight/v1')
        self.assertEqual(summary['status'], 'passed')
        self.assertEqual(summary['scope'],
                         'workflow and source checks only; full verification still required')
        self.assertEqual(summary['exitCode'], 0)
        self.assertEqual(summary['startedAt'], mid['startedAt'])
        self.assertIsInstance(summary['seconds'], float)
        self.assertNotIsInstance(summary['seconds'], bool)
        self.assertGreaterEqual(summary['seconds'], 0.0)
        self.assertEqual(round(summary['seconds'], 3), summary['seconds'])

        for index, (expected_name, expected_argv) in enumerate((
                ('first', [sys.executable, '-c', 'pass']),
                ('second', observer_cmd))):
            stage = summary['stages'][index]
            self.assertEqual(set(stage.keys()),
                             {'name', 'argv', 'status', 'exitCode', 'advisory', 'log',
                              'startedAt', 'seconds'})
            self.assertEqual(stage['name'], expected_name)
            self.assertEqual(stage['argv'], expected_argv)
            self.assertEqual(stage['status'], 'passed')
            self.assertEqual(stage['exitCode'], 0)
            self.assertIs(stage['advisory'], False)
            self.assertEqual(stage['log'], f'{expected_name}.log')
            self.assertIsInstance(stage['startedAt'], str)
            self.assertRegex(stage['startedAt'], iso_utc_second)
            self.assertIsInstance(stage['seconds'], float)
            self.assertNotIsInstance(stage['seconds'], bool)
            self.assertGreaterEqual(stage['seconds'], 0.0)
            self.assertEqual(round(stage['seconds'], 3), stage['seconds'])
        self.assertEqual(summary['stages'][0]['startedAt'], finished_first['startedAt'])
        self.assertEqual(summary['stages'][0]['seconds'], finished_first['seconds'])
        self.assertEqual(summary['stages'][1]['startedAt'], running['startedAt'])


class BaselinePromotionResolution(unittest.TestCase):
    SHA = 'a' * 40
    HEAD = 'b' * 40
    IDENTITIES = {'head_repo': 'owner/engine', 'head_is_fork': 'false',
                  'association': 'MEMBER', 'pr_author': 'author', 'merged_by': 'merger'}

    def merged_pr(self, *, sha=None, head=None, number=231,
                  merged_at='2026-10-21T08:15:30Z'):
        return {'state': 'closed', 'merged': True,
                'merge_commit_sha': self.SHA if sha is None else sha,
                'head': {'sha': self.HEAD if head is None else head,
                         'repo': {'full_name': 'owner/engine', 'fork': False}}, 'number': number,
                'html_url': f'https://github.com/owner/engine/pull/{number}',
                'merged_at': merged_at, 'base': {'ref': 'main'},
                'author_association': 'MEMBER', 'user': {'login': 'author'},
                'merged_by': {'login': 'merger'}}

    def resolver_record(self, pages, *, sha=None, event='push', inputs=None, raw_json=None,
                        details=None, raw_details=None, detail_number=None, detail_exit=0, api_exit=0,
                        merge_pages=None, raw_merge_pages=None, merge_exit=0,
                        ref='refs/heads/main', workflow=None, expected_code=0,
                        authorize=False, permissions=None, actor='merger'):
        if workflow is None:
            workflow = (ROOT / CI_SOURCES[2]).read_text()
        script = job_script(workflow, 'promote-guard', 'Resolve the merged PR')
        self.assertNotIn('${{', script)
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            gh = root / 'gh'
            # Only the API transport is fake; bash and python3 run the workflow's
            # actual selection and output formatting against the fixture JSON.
            # Responses are embedded in this executable; it follows no fixture
            # path supplied by a command or environment variable.
            details = self.merged_pr(sha=sha) if details is None else details
            pages_text = json.dumps(pages) if raw_json is None else raw_json
            details_text = json.dumps(details) if raw_details is None else raw_details
            # A dispatch also reads the pull requests its merge commit lists:
            # unless a row says otherwise, that is the one PR the PR read describes.
            if raw_merge_pages is None:
                raw_merge_pages = json.dumps([[details]] if merge_pages is None else merge_pages)
            if detail_number is None:
                detail_number = details.get('number', 231) if isinstance(details, dict) else 231
            permissions = {'author': ('write', 0), 'merger': ('write', 0)} if permissions is None else permissions
            gh.write_text('#!' + sys.executable + ' -I\n'
                'import os, pathlib, sys\n'
                f'pages = {pages_text!r}\ndetails = {details_text!r}\n'
                f'merge_pages = {raw_merge_pages!r}\nmerge_exit = {merge_exit!r}\n'
                f'api_exit = {api_exit!r}\ndetail_exit = {detail_exit!r}\n'
                f'number = {detail_number!r}\npermissions = {permissions!r}\n'
                'args = sys.argv[1:]\n'
                'with pathlib.Path(__file__).with_name("lookup").open("a") as log:\n'
                '    log.write(" ".join(args) + "\\n")\n'
                # One paged PR list per event: a push asks for the pushed SHA,
                # a dispatch for its merge_commit input, and neither gets the other's.
                'dispatch = os.environ["EVENT_NAME"] == "workflow_dispatch"\n'
                'if args == ["api", "--paginate", "--slurp", "repos/owner/engine/commits/"\n'
                '            + os.environ["INPUT_MERGE_SHA" if dispatch else "SHA"]\n'
                '            + "/pulls?per_page=100"]:\n'
                '    sys.stdout.write(merge_pages if dispatch else pages)\n'
                '    raise SystemExit(merge_exit if dispatch else api_exit)\n'
                'if args == ["api", "repos/owner/engine/pulls/" + str(number)]:\n'
                '    sys.stdout.write(details)\n'
                '    raise SystemExit(detail_exit)\n'
                'prefix = "repos/owner/engine/collaborators/"\n'
                'if (len(args) == 4 and args[0] == "api" and args[2:] == ["--jq", ".permission"]\n'
                '        and args[1].startswith(prefix) and args[1].endswith("/permission")):\n'
                '    user = args[1][len(prefix):-len("/permission")]\n'
                '    permission, code = permissions.get(user, ("none", 0))\n'
                '    if permission: print(permission)\n'
                '    raise SystemExit(code)\n'
                'raise SystemExit(2)\n')
            gh.chmod(0o755)
            # The retry interval is recorded, never waited for.
            sleeper = root / 'sleep'
            sleeper.write_text('#!' + sys.executable + ' -I\n'
                'import pathlib, sys\n'
                'with pathlib.Path(__file__).with_name("sleeps").open("a") as log:\n'
                '    log.write(" ".join(sys.argv[1:]) + "\\n")\n')
            sleeper.chmod(0o755)
            sleeps = root / 'sleeps'
            output = root / 'outputs'
            log = root / 'lookup'
            summary = root / 'summary'
            env = {**os.environ, 'EVENT_NAME': event, 'SHA': self.SHA if sha is None else sha,
                   'GH_TOKEN': 'fixture-token', 'REPO': 'owner/engine', 'REF': ref,
                   'PUSH_ACTOR': actor,
                   'INPUT_MERGE_SHA': '', 'INPUT_HEAD_SHA': '', 'INPUT_PR_NUMBER': '',
                   'INPUT_PR_URL': '', 'INPUT_MERGED_AT': '', **(inputs or {}),
                   'GITHUB_STEP_SUMMARY': str(summary), 'GITHUB_OUTPUT': str(output),
                   'PATH': str(root) + os.pathsep + os.environ.get('PATH', '')}
            ran = subprocess.run(['bash', '--noprofile', '--norc', '-eo', 'pipefail', '-c', script], env=env,
                                 text=True, capture_output=True)
            self.assertEqual(ran.returncode, expected_code, ran.stdout + ran.stderr)
            if expected_code:
                self.assertNotIn('authz: allowed', summary.read_text() if summary.exists() else '')
            lines = output.read_text().splitlines() if output.exists() else []
            values = dict(line.split('=', 1) for line in lines)
            self.assertEqual(len(values), len(lines), 'duplicate step outputs')
            authorization = None
            allowed = root / 'authorized'
            if authorize and ran.returncode == 0 and values.get('ok') == 'true':
                step = ci_preflight._step_named(ci_preflight._steps(_jobs(workflow)['promote-guard']),
                                                '      - name: ' + PROMOTION_AUTHORIZATION_STEP)
                self.assertEqual(ci_preflight._step_values(step, 'if'), ["steps.pr.outputs.ok == 'true'"])
                bindings = ci_preflight._step_block(step, 'env')
                self.assertTrue(bindings)
                context = {'github.event_name': event, 'github.repository': 'owner/engine',
                           'github.token': 'fixture-token'}
                auth_env = dict(env, GITHUB_OUTPUT=str(allowed))
                for binding in bindings[1:]:
                    key, value = binding.strip().split(': ', 1)
                    expression = re.fullmatch(r'\$\{\{ (.+) \}\}', value)
                    if expression:
                        source = expression.group(1)
                        if source.startswith('steps.pr.outputs.'):
                            auth_env[key] = values.get(source.removeprefix('steps.pr.outputs.'), '')
                        else:
                            self.assertIn(source, context, 'unexpected workflow binding')
                            auth_env[key] = context[source]
                    else:
                        auth_env[key] = json.loads(value)
                authorization = subprocess.run(
                    ['bash', '--noprofile', '--norc', '-eo', 'pipefail', '-c',
                     job_script(workflow, 'promote-guard', PROMOTION_AUTHORIZATION_STEP)],
                    env=auth_env, text=True, capture_output=True)
            return {'resolver': ran, 'values': values,
                    'authorization': authorization,
                    'authorized': allowed.read_text() if allowed.exists() else '',
                    'summary': summary.read_text() if summary.exists() else '',
                    'sleeps': sleeps.read_text() if sleeps.exists() else '',
                    'lookup': log.read_text() if log.exists() else ''}

    def run_resolver(self, pages, **kwargs):
        record = self.resolver_record(pages, **kwargs)
        return record['values'], record['resolver'].stdout, bool(record['lookup'])

    def test_push_returns_exact_five_values_for_one_merged_pr(self):
        for sha, head, number, merged_at in (
                (self.SHA, self.HEAD, 231, '2026-10-21T08:15:30Z'),
                ('c' * 40, 'd' * 40, 466, '2026-10-22T03:04:05Z')):
            with self.subTest(sha=sha, pr=number):
                pr = self.merged_pr(sha=sha, head=head, number=number, merged_at=merged_at)
                values, stdout, called = self.run_resolver([[pr]], sha=sha, details=pr)
                self.assertEqual(values, {
                    'merge_sha': sha, 'head_sha': head, 'pr_number': str(number),
                    'pr_url': f'https://github.com/owner/engine/pull/{number}',
                    'merged_at': merged_at, 'ok': 'true', **self.IDENTITIES})
                self.assertNotIn('::notice::', stdout)
                self.assertTrue(called)

    def test_push_reads_response_larger_than_linux_environment_limit(self):
        """The 131,072-byte limit per environment string exists only on Linux.

        This catches the transport regression on the CLOUD host, not on macOS.
        """
        pr = dict(self.merged_pr(), body='界' * 50_000)
        raw_json = json.dumps([[pr]], ensure_ascii=False)
        self.assertGreater(len(raw_json.encode('utf-8')), 131_072)
        values, stdout, called = self.run_resolver(None, raw_json=raw_json)
        self.assertEqual(values, {
            'merge_sha': self.SHA, 'head_sha': self.HEAD, 'pr_number': '231',
            'pr_url': 'https://github.com/owner/engine/pull/231',
            'merged_at': '2026-10-21T08:15:30Z', 'ok': 'true', **self.IDENTITIES})
        self.assertNotIn('::notice::', stdout)
        self.assertTrue(called)

    def test_push_defers_with_notice_and_no_metadata_without_one_match(self):
        pr = self.merged_pr()
        second = self.merged_pr(head='c' * 40, number=466)
        missing_merged_at = {key: value for key, value in pr.items() if key != 'merged_at'}
        cases = (
            ('another merge commit', [[dict(pr, merge_commit_sha='d' * 40)]]),
            ('open with merge time', [[dict(pr, state='open')]]),
            ('closed unmerged', [[dict(pr, merged_at=None)]]),
            ('missing merge time', [[missing_merged_at]]),
            ('two matches', [[pr, second]]),
            ('two matches across pages', [[pr], [second]]),
            ('empty list', [[]]),
            ('no pages', []),
            ('another base', [[dict(pr, base={'ref': 'release'})]]),
            ('null base', [[dict(pr, base=None)]]),
            ('missing base', [[{key: value for key, value in pr.items() if key != 'base'}]]),
        )
        lookup = f'api --paginate --slurp repos/owner/engine/commits/{self.SHA}/pulls?per_page=100'
        refusal = (f'DEFERRED_NOT_FOUND: no merged PR found for {self.SHA} after 3 attempts; '
                   'baseline unchanged')
        for name, pages in cases:
            with self.subTest(case=name):
                # expectation corrected: one lookup and a green skip -> three
                # lookups, two 20-second sleeps and a refusal for the two empty
                # answers, because only an empty association answer may be late.
                if name == 'no pages':
                    # expectation corrected: three lookups, two 20-second sleeps
                    # and DEFERRED_NOT_FOUND -> one lookup, no sleep and the
                    # authz refusal, because an answer with no page at all is
                    # an anomaly that fails at once, never an empty answer.
                    record = self.resolver_record(pages, expected_code=1)
                    self.assertEqual(record['values'], {})
                    self.assertEqual(record['resolver'].stdout,
                                     '::error title=authz::merged PR response has no page\n')
                    self.assertEqual(record['summary'],
                                     'authz: REFUSED: merged PR response has no page\n')
                    self.assertEqual(record['lookup'].splitlines(), [lookup])
                    self.assertEqual(record['sleeps'], '')
                    continue
                empty = name == 'empty list'
                record = self.resolver_record(pages, expected_code=1 if empty else 0)
                self.assertEqual(record['values'], {'ok': 'false'})
                if empty:
                    self.assertEqual(record['resolver'].stdout, ''.join(
                        f'::notice::No merged PR found for {self.SHA} (attempt {attempt}/3); '
                        'retrying in 20 seconds\n' for attempt in (1, 2))
                        + f'::error title=baseline-promotion::{refusal}\n')
                    self.assertEqual(record['summary'], f'baseline promotion: {refusal}\n')
                    self.assertEqual(record['lookup'].splitlines(), [lookup] * 3)
                    self.assertEqual(record['sleeps'], '20\n20\n')
                    continue
                count = 2 if name.startswith('two matches') else 0
                self.assertEqual(record['resolver'].stdout,
                                 f'::notice::found {count} merged PRs with merge '
                                 f'commit {self.SHA} and base main; skipping\n')
                self.assertEqual(record['lookup'].splitlines(), [lookup])
                self.assertEqual(record['sleeps'], '')

    def test_push_defers_on_malformed_json_without_metadata(self):
        valid_pages = json.dumps([[self.merged_pr()]])
        invalid_constants = [
            json.dumps([[dict(self.merged_pr(), merged_at=None)]]).replace('null', constant)
            for constant in ('NaN', 'Infinity', '-Infinity')]
        for raw_json in ('', '{', valid_pages[:-1], valid_pages + '\ntrailing garbage',
                         *invalid_constants):
            with self.subTest(raw_json=raw_json):
                values, stdout, called = self.run_resolver(None, raw_json=raw_json)
                self.assertEqual(values, {'ok': 'false'})
                self.assertEqual(stdout, '::notice::invalid merged PR response JSON; skipping\n')
                self.assertTrue(called)

    def test_push_defers_on_deeply_nested_json_without_metadata(self):
        values, stdout, called = self.run_resolver(None, raw_json='[' * 100_000)
        self.assertEqual(values, {'ok': 'false'})
        self.assertEqual(stdout, '::notice::invalid merged PR response JSON; skipping\n')
        self.assertTrue(called)

    def test_push_requires_an_array_of_page_arrays_of_pr_objects(self):
        pr = self.merged_pr()
        for pages in (None, {}, {'pages': [[pr]]}, pr, 231, True, 'not an array',
                      [pr], [[pr], None], [[pr], {'other': pr}],
                      [[pr], [None]], [[pr], [231]], [[pr], ['not a PR']]):
            with self.subTest(pages=pages):
                values, stdout, called = self.run_resolver(pages)
                self.assertEqual(values, {'ok': 'false'})
                self.assertEqual(stdout,
                                 '::notice::invalid merged PR response page array; skipping\n')
                self.assertTrue(called)

    def test_push_selects_matching_pr_across_pages_among_unrelated_prs(self):
        pr = self.merged_pr()
        pages = [[dict(pr, merge_commit_sha='c' * 40)],
                 [dict(pr, state='closed', merged_at=None), pr],
                 [dict(pr, base={'ref': 'release'})]]
        values, stdout, called = self.run_resolver(pages)
        self.assertEqual(values, {
            'merge_sha': self.SHA, 'head_sha': self.HEAD, 'pr_number': '231',
            'pr_url': 'https://github.com/owner/engine/pull/231',
            'merged_at': '2026-10-21T08:15:30Z', 'ok': 'true', **self.IDENTITIES})
        self.assertNotIn('::notice::', stdout)
        self.assertTrue(called)

    def test_push_treats_json_quotes_and_shell_text_as_data(self):
        pr = self.merged_pr()
        pr['title'] = '\nPY\nraise SystemExit(99)\n\'"$()`\n'
        pr['html_url'] += '?literal=$(printf injected)`printf injected`\'";'
        values, stdout, called = self.run_resolver([[pr]], details=pr)
        self.assertEqual(values, {
            'merge_sha': self.SHA, 'head_sha': self.HEAD, 'pr_number': '231',
            'pr_url': pr['html_url'], 'merged_at': pr['merged_at'], 'ok': 'true', **self.IDENTITIES})
        self.assertNotIn('::notice::', stdout)
        self.assertTrue(called)

    def test_dispatch_returns_exact_inputs_after_verifying_the_pr(self):
        record = self.resolver_record(
            [[self.merged_pr()]], sha='f' * 40, event='workflow_dispatch',
            inputs=self.dispatch_inputs(), details=self.dispatch_pr())
        self.assertEqual(record['values'], {
            'merge_sha': 'd' * 40, 'head_sha': 'e' * 40, 'pr_number': '712',
            'pr_url': 'https://github.com/owner/engine/pull/712',
            'merged_at': '2026-10-20T01:02:03Z', 'ok': 'true'})
        self.assertNotIn('::notice::', record['resolver'].stdout)
        # expectation corrected: one read (the PR record) -> two reads, because a
        # dispatch now also reads the pull requests its merge commit lists.
        self.assertEqual(record['lookup'], self.DISPATCH_PR_READ + self.DISPATCH_MERGE_READ)

    def test_dispatch_refuses_a_39_character_merge_commit_with_its_exact_message(self):
        reason = 'merge_commit must be exactly 40 lowercase hexadecimal characters'
        record = self.resolver_record(
            [], event='workflow_dispatch', details=self.dispatch_pr(), expected_code=1,
            inputs=dict(self.dispatch_inputs(), INPUT_MERGE_SHA='d' * 39))
        self.assertEqual(record['resolver'].stdout, f'::error title=authz::{reason}\n')
        self.assertEqual(record['summary'], f'authz: REFUSED: {reason}\n')
        self.assertEqual(record['values'], {})
        self.assertEqual(record['lookup'], '')

    def test_dispatch_refuses_a_merge_commit_that_lists_another_pr_with_its_exact_message(self):
        reason = 'merge_commit must list exactly pull request 712'
        pr = self.dispatch_pr()
        other = dict(pr, number=713, html_url='https://github.com/owner/engine/pull/713')
        for name, merge_pages in (('another PR', [[other]]),
                                  ('that PR and another', [[pr], [other]]),
                                  ('no PR', [[]])):
            with self.subTest(merge_commit_lists=name):
                record = self.resolver_record(
                    [], event='workflow_dispatch', inputs=self.dispatch_inputs(), details=pr,
                    merge_pages=merge_pages, authorize=True, expected_code=1)
                self.assertEqual(record['resolver'].stdout, f'::error title=authz::{reason}\n')
                self.assertEqual(record['summary'], f'authz: REFUSED: {reason}\n')
                self.assertEqual(record['values'], {})
                self.assertIsNone(record['authorization'])
                self.assertEqual(record['lookup'], self.DISPATCH_PR_READ + self.DISPATCH_MERGE_READ)

    # What a dispatch reads, in order: the PR record its pr_number names, then
    # the pull requests its merge_commit lists.
    DISPATCH_PR_READ = 'api repos/owner/engine/pulls/712\n'
    DISPATCH_MERGE_READ = ('api --paginate --slurp repos/owner/engine/commits/' + 'd' * 40
                           + '/pulls?per_page=100\n')
    # Each dispatch input is refused by its own format check, before any read.
    DISPATCH_FORMAT_REFUSALS = {
        'INPUT_MERGE_SHA': 'merge_commit must be exactly 40 lowercase hexadecimal characters',
        'INPUT_HEAD_SHA': 'head_sha must be exactly 40 lowercase hexadecimal characters',
        'INPUT_PR_NUMBER': 'pr_number must be a positive decimal integer',
        'INPUT_PR_URL': 'pr_url must equal https://github.com/owner/engine/pull/712',
        'INPUT_MERGED_AT': ('merged_at must be an ISO-8601 UTC timestamp in '
                            'YYYY-MM-DDTHH:MM:SSZ form'),
    }

    def dispatch_pr(self):
        return self.merged_pr(sha='d' * 40, head='e' * 40, number=712,
                              merged_at='2026-10-20T01:02:03Z')

    def dispatch_inputs(self):
        return {'INPUT_MERGE_SHA': 'd' * 40, 'INPUT_HEAD_SHA': 'e' * 40,
                'INPUT_PR_NUMBER': '712', 'INPUT_PR_URL': 'https://github.com/owner/engine/pull/712',
                'INPUT_MERGED_AT': '2026-10-20T01:02:03Z'}

    def changed_pr(self, changes):
        pr = self.merged_pr()
        for path, value in changes:
            target = pr
            for key in path[:-1]:
                target = target[key]
            target[path[-1]] = value
        return pr

    def test_push_authorizes_the_selected_full_pr_response_without_payload_fields(self):
        pr = self.merged_pr()
        summary_pr = {key: value for key, value in pr.items() if key not in ('merged', 'merged_by')}
        record = self.resolver_record([[summary_pr]], details=pr, authorize=True)
        self.assertEqual(record['resolver'].returncode, 0)
        self.assertEqual(record['values']['merged_by'], 'merger')
        self.assertIsNotNone(record['authorization'])
        self.assertEqual(record['authorization'].returncode, 0,
                         record['authorization'].stdout + record['authorization'].stderr)
        self.assertEqual(record['authorized'], 'ok=true\n')
        self.assertIn('authz: allowed (push by author)', record['summary'])
        self.assertEqual(record['lookup'].splitlines(), [
            f'api --paginate --slurp repos/owner/engine/commits/{self.SHA}/pulls?per_page=100',
            'api repos/owner/engine/pulls/231',
            'api repos/owner/engine/collaborators/merger/permission --jq .permission'])

    def test_push_resolved_foreign_heads_and_untrusted_identities_never_authorize(self):
        cases = (
            ([(('head', 'repo', 'full_name'), 'outside/fork')], None, 'another repository'),
            ([(('head', 'repo', 'fork'), True)], None, 'from a fork'),
            ([(('author_association',), 'NONE'), (('user', 'login'), 'outsider')],
             {'outsider': ('read', 0)}, 'author outsider'),
            ([(('author_association',), 'CONTRIBUTOR')],
             {'author': ('write', 1)}, 'author author'),
            ([], {'merger': ('read', 0)}, 'push merger merger'),
            ([], {'merger': ('write', 1)}, 'push merger merger'),
            ([], {'merger': ('', 1)}, 'push merger merger'),
        )
        for changes, permissions, message in cases:
            with self.subTest(changes=changes, permissions=permissions):
                details = self.changed_pr(changes)
                record = self.resolver_record([[self.merged_pr()]], details=details,
                                               authorize=True, permissions=permissions)
                self.assertEqual(record['resolver'].returncode, 0)
                self.assertIsNotNone(record['authorization'])
                self.assertEqual(record['authorization'].returncode, 1,
                                 record['authorization'].stdout + record['authorization'].stderr)
                self.assertIn('authz: REFUSED:', record['summary'])
                self.assertIn(message, record['summary'])
                self.assertNotIn('authz: allowed', record['summary'])
                self.assertEqual(record['authorized'], '')

    def test_push_allows_api_bot_identities_and_private_member_permission_fallback(self):
        cases = [
            ([(('user', 'login'), bot), (('author_association',), 'NONE')], {})
            for bot in ('dependabot[bot]', 'pineforge-app[bot]')]
        # The merger still needs a permission when the author is a bot.
        cases = [(changes, {'merger': ('write', 0)}) for changes, _ in cases]
        cases += [([(('merged_by', 'login'), bot)], {})
                  for bot in ('dependabot[bot]', 'pineforge-app[bot]')]
        cases += [([(('author_association',), 'CONTRIBUTOR')],
                   {'author': (permission, 0), 'merger': ('write', 0)})
                  for permission in ('admin', 'maintain', 'write')]
        for changes, permissions in cases:
            with self.subTest(changes=changes, permissions=permissions):
                record = self.resolver_record([[self.merged_pr()]], details=self.changed_pr(changes),
                                               authorize=True, permissions=permissions)
                self.assertEqual(record['authorization'].returncode, 0,
                                 record['authorization'].stdout + record['authorization'].stderr)
                self.assertEqual(record['authorized'], 'ok=true\n')
                self.assertNotIn('REFUSED', record['summary'])

    def test_push_unmatched_or_ambiguous_prs_never_reach_authorization(self):
        pr = self.merged_pr()
        # expectation corrected: the empty answer [] -> [[]], because an answer
        # with no page at all now fails at once; one empty page is the empty
        # answer that is retried and then refused.
        for pages in ([[]], [[dict(pr, merged_at=None)]], [[pr, self.merged_pr(number=466)]]):
            with self.subTest(pages=pages):
                # expectation corrected: exit 0 -> 1 and 1 -> 3 lookups for the
                # empty answer, because it is retried and then refused.
                record = self.resolver_record(pages, authorize=True,
                                               expected_code=0 if any(pages) else 1)
                self.assertEqual(record['values'], {'ok': 'false'})
                self.assertIsNone(record['authorization'])
                self.assertEqual(record['authorized'], '')
                self.assertIn('::notice::', record['resolver'].stdout)
                self.assertEqual(len(record['lookup'].splitlines()), 1 if any(pages) else 3)

    def test_push_refuses_unreadable_full_pr_responses_and_api_failures(self):
        for raw in ('', '{', 'null', '[]', '231', 'NaN', '[' * 100_000):
            with self.subTest(raw=raw[:30]):
                record = self.resolver_record([[self.merged_pr()]], raw_details=raw,
                                               authorize=True, expected_code=1)
                self.assertEqual(record['values'], {})
                self.assertIsNone(record['authorization'])
                self.assertEqual(record['authorized'], '')
                self.assertIn('authz: REFUSED:', record['summary'])
        for kwargs in ({'api_exit': 1}, {'detail_exit': 1}):
            with self.subTest(api_failure=kwargs):
                record = self.resolver_record([[self.merged_pr()]], authorize=True,
                                               expected_code=1, **kwargs)
                self.assertEqual(record['values'], {})
                self.assertIsNone(record['authorization'])
                self.assertEqual(record['authorized'], '')
                self.assertNotIn('authz: allowed', record['summary'])

    def test_push_refuses_changed_full_pr_merge_base_head_or_number(self):
        for path, value in (
                (('number',), 466), (('state',), 'open'), (('merged',), False),
                (('merged',), None), (('merged',), 'true'),
                (('merge_commit_sha',), 'c' * 40), (('base', 'ref'), 'release'),
                (('head', 'sha'), 'd' * 40), (('merged_at',), '2026-10-20T01:02:03Z')):
            with self.subTest(path=path, value=value):
                record = self.resolver_record([[self.merged_pr()]],
                                               details=self.changed_pr([(path, value)]),
                                               detail_number=231, authorize=True, expected_code=1)
                self.assertEqual(record['values'], {})
                self.assertIsNone(record['authorization'])
                self.assertEqual(record['authorized'], '')
                self.assertIn('resolved PR no longer matches the pushed merge', record['summary'])

    def test_push_refuses_empty_unreadable_or_multiline_required_pr_fields(self):
        paths = (('html_url',), ('head', 'sha'), ('base', 'ref'), ('merged_at',),
                 ('head', 'repo', 'full_name'), ('author_association',),
                 ('user', 'login'), ('merged_by', 'login'))
        for path in paths:
            for value in ('', '   ', None, [], {}, True, 'bad\nok=true', 'bad\rvalue', 'bad\x00value'):
                with self.subTest(path=path, value=value):
                    record = self.resolver_record([[self.merged_pr()]],
                                                   details=self.changed_pr([(path, value)]),
                                                   authorize=True, expected_code=1)
                    self.assertEqual(record['values'], {})
                    self.assertEqual(record['authorized'], '')
                    self.assertIsNone(record['authorization'])
                    self.assertIn('empty or unreadable PR field', record['summary'])
        for value in ('', None, 'false', 0, 1):
            with self.subTest(fork=value):
                values, stdout, _ = self.run_resolver(
                    [[self.merged_pr()]], details=self.changed_pr([(('head', 'repo', 'fork'), value)]),
                    expected_code=1)
                self.assertEqual(values, {})
                self.assertIn('empty or unreadable PR field: head.repo.fork', stdout)
        for number in (None, '', True, 0, -1, '231'):
            with self.subTest(number=number):
                values, stdout, _ = self.run_resolver(
                    [[dict(self.merged_pr(), number=number)]], expected_code=1)
                self.assertEqual(values, {})
                self.assertIn('empty or unreadable PR number', stdout)

    def test_full_pr_number_type_control_refuses_boolean_one(self):
        workflow = (ROOT / CI_SOURCES[2]).read_text()
        selected = self.merged_pr(number=1)
        details = dict(selected, number=True)
        values, stdout, _ = self.run_resolver(
            [[selected]], details=details, detail_number=1, expected_code=1)
        self.assertEqual(values, {})
        self.assertIn('resolved PR no longer matches the pushed merge', stdout)
        changed = in_step(workflow, 'promote-guard', 'Resolve the merged PR',
                          'type(pr.get("number")) is not int', 'False')
        sources = [(ROOT / path).read_text() for path in CI_SOURCES]
        sources[2] = changed
        self.assertIn('baseline promotion must start with the pinned read-only promote-guard',
                      ci_workflow_findings(*sources))
        values, _, _ = self.run_resolver(
            [[selected]], details=details, detail_number=1, workflow=changed)
        self.assertEqual(values['pr_number'], '1')
        self.assertEqual(values['ok'], 'true')

    def test_resolver_sha_controls_refuse_invalid_pushed_and_head_hashes(self):
        workflow = (ROOT / CI_SOURCES[2]).read_text()
        for name, value, kwargs in (
                ('sha', '', {'sha': ''}),
                ('sha', 'x' * 40, {'sha': 'x' * 40}),
                ('head_sha', 'short', {}),
                ('head_sha', 'x' * 40, {})):
            with self.subTest(field=name, value=value):
                pr = self.merged_pr(sha=value) if name == 'sha' else self.merged_pr(head=value)
                values, stdout, _ = self.run_resolver([[pr]], details=pr, expected_code=1, **kwargs)
                self.assertEqual(values, {})
                self.assertIn('empty or unreadable', stdout)
                changed = in_step(workflow, 'promote-guard', 'Resolve the merged PR',
                                  f'if not re.fullmatch(r"[0-9a-f]{{40}}", {name}):', 'if False:')
                sources = [(ROOT / path).read_text() for path in CI_SOURCES]
                sources[2] = changed
                self.assertIn('baseline promotion must start with the pinned read-only promote-guard',
                              ci_workflow_findings(*sources))
                values, _, _ = self.run_resolver([[pr]], details=pr, workflow=changed, **kwargs)
                self.assertEqual(values['ok'], 'true')

    def test_dispatch_keeps_its_guard_arm_and_all_five_inputs(self):
        record = self.resolver_record([], event='workflow_dispatch', inputs=self.dispatch_inputs(),
                                       details=self.dispatch_pr(), authorize=True)
        self.assertEqual(record['authorization'].returncode, 0,
                         record['authorization'].stdout + record['authorization'].stderr)
        self.assertEqual(record['authorized'], 'ok=true\n')
        self.assertIn('authz: allowed (workflow_dispatch)', record['summary'])
        # expectation corrected: one read (the PR record) -> two reads, because a
        # dispatch now also reads the pull requests its merge commit lists.
        self.assertEqual(record['lookup'], self.DISPATCH_PR_READ + self.DISPATCH_MERGE_READ)
        self.assertEqual(set(self.DISPATCH_FORMAT_REFUSALS), set(self.dispatch_inputs()))
        for key, reason in self.DISPATCH_FORMAT_REFUSALS.items():
            for value in ('', '   ', 'bad\nok=true', 'bad\rvalue'):
                with self.subTest(input=key, value=value):
                    inputs = dict(self.dispatch_inputs(), **{key: value})
                    values, stdout, called = self.run_resolver(
                        [], event='workflow_dispatch', inputs=inputs, expected_code=1)
                    self.assertEqual(values, {})
                    self.assertFalse(called)
                    # expectation corrected: 'empty or unreadable dispatch input' ->
                    # the input's own format message, because the shared blank-input
                    # loop is gone and each input is refused by its own check.
                    self.assertIn(reason, stdout)
        # The pr_url input must be this repository's URL of that PR, exactly.
        for value in ('https://github.com/owner/other/pull/712',
                      'https://github.com/owner/engine/pull/713',
                      'https://github.com/owner/engine/pull/712/'):
            with self.subTest(pr_url=value):
                values, stdout, called = self.run_resolver(
                    [], event='workflow_dispatch', expected_code=1,
                    inputs=dict(self.dispatch_inputs(), INPUT_PR_URL=value))
                self.assertEqual(values, {})
                self.assertFalse(called)
                self.assertIn(self.DISPATCH_FORMAT_REFUSALS['INPUT_PR_URL'], stdout)
        pr = self.dispatch_pr()
        # expectation corrected: a PR record whose html_url names another
        # repository was refused ('pr_url does not match') -> it is accepted, and
        # the recorded pr_url is the checked input, because the PR record's
        # html_url is no longer read: the pr_url input must instead equal this
        # repository's URL of that PR (the rows above).
        moved = self.resolver_record(
            [], event='workflow_dispatch', inputs=self.dispatch_inputs(),
            details=dict(pr, html_url='https://github.com/owner/other/pull/712'), detail_number=712)
        self.assertEqual(moved['values'], {
            'merge_sha': 'd' * 40, 'head_sha': 'e' * 40, 'pr_number': '712',
            'pr_url': 'https://github.com/owner/engine/pull/712',
            'merged_at': '2026-10-20T01:02:03Z', 'ok': 'true'})
        cases = (
            ('pr_number', dict(pr, number=713), 'pr_number does not match'),
            ('merge_commit', dict(pr, merge_commit_sha='c' * 40), 'merge_commit does not match'),
            ('head_sha', dict(pr, head={'sha': 'c' * 40}), 'head_sha does not match'),
            ('merged_at', dict(pr, merged_at='2026-10-21T01:02:03Z'), 'merged_at does not match'),
            # expectation corrected: 'dispatch PR is not merged into main' (both
            # rows) -> one message per check, because the merged flag and the
            # base ref are now two separate checks.
            ('unmerged', dict(pr, merged=False), 'pr_number API record is not merged'),
            ('wrong base', dict(pr, base={'ref': 'other'}),
             'pr_number API record does not use base main'),
        )
        for field, details, reason in cases:
            with self.subTest(api_field=field):
                refused = self.resolver_record(
                    [], event='workflow_dispatch', inputs=self.dispatch_inputs(), details=details,
                    detail_number=712, authorize=True, expected_code=1)
                self.assertEqual(refused['lookup'], self.DISPATCH_PR_READ)
                self.assertEqual(refused['values'], {})
                self.assertIsNone(refused['authorization'])
                self.assertIn('authz: REFUSED: ' + reason, refused['summary'])
        for raw_details, detail_exit, reason in (
                # expectation corrected: 'unreadable dispatch PR response' ->
                # 'pr_number API lookup returned an empty response', because an
                # empty answer now has its own check before the record is parsed.
                ('', 0, 'pr_number API lookup returned an empty response'),
                ('{}', 0, 'pr_number does not match'),
                (None, 1, 'pr_number API lookup failed')):
            with self.subTest(response=raw_details, exit_code=detail_exit):
                refused = self.resolver_record(
                    [], event='workflow_dispatch', inputs=self.dispatch_inputs(), details=pr,
                    raw_details=raw_details, detail_exit=detail_exit, authorize=True, expected_code=1)
                self.assertEqual(refused['lookup'], self.DISPATCH_PR_READ)
                self.assertEqual(refused['values'], {})
                self.assertIsNone(refused['authorization'])
                self.assertIn('authz: REFUSED: ' + reason, refused['summary'])

    def test_push_and_dispatch_refuse_unsupported_refs_before_api_or_checkout(self):
        for event in ('push', 'workflow_dispatch'):
            for ref in ('', 'refs/heads/develop', 'refs/tags/v1'):
                with self.subTest(event=event, ref=ref):
                    values, stdout, called = self.run_resolver(
                        [[self.merged_pr()]], event=event, ref=ref,
                        inputs=self.dispatch_inputs(), expected_code=1)
                    self.assertEqual(values, {})
                    self.assertFalse(called)
                    self.assertIn('baseline promotion requires refs/heads/main', stdout)

    def test_resolver_refusal_mutations_change_real_results_and_report_findings(self):
        workflow = (ROOT / CI_SOURCES[2]).read_text()
        cases = (
            ('          [ "$REF" = refs/heads/main ] || fail "baseline promotion requires refs/heads/main"\n',
             '', {'event': 'workflow_dispatch', 'ref': 'refs/heads/develop',
                   'inputs': self.dispatch_inputs(), 'details': self.dispatch_pr()}),
            ('pr.get("merged") is not True', 'False',
             {'details': dict(self.merged_pr(), merged=False)}),
            ('field(pr, "head", "sha") != field(selected, "head", "sha")', 'False',
             {'details': self.changed_pr([(('head', 'sha'), 'c' * 40)])}),
            ('field(pr, "merged_at") != field(selected, "merged_at")', 'False',
             {'details': dict(self.merged_pr(), merged_at='2026-10-20T01:02:03Z')}),
        )
        for before, after, kwargs in cases:
            with self.subTest(refusal=before):
                baseline, _, _ = self.run_resolver([[self.merged_pr()]], expected_code=1, **kwargs)
                self.assertEqual(baseline, {})
                changed = in_step(workflow, 'promote-guard', 'Resolve the merged PR', before, after)
                self.assertNotEqual(changed, workflow)
                sources = [(ROOT / path).read_text() for path in CI_SOURCES]
                sources[2] = changed
                self.assertIn('baseline promotion must start with the pinned read-only promote-guard',
                              ci_workflow_findings(*sources))
                values, _, _ = self.run_resolver([[self.merged_pr()]], workflow=changed, **kwargs)
                self.assertEqual(values['ok'], 'true')

    def test_resolver_nesting_control_detects_a_removed_recursion_skip(self):
        workflow = (ROOT / CI_SOURCES[2]).read_text()
        changed = in_step(workflow, 'promote-guard', 'Resolve the merged PR',
                          'except (ValueError, RecursionError):', 'except ValueError:')
        sources = [(ROOT / path).read_text() for path in CI_SOURCES]
        sources[2] = changed
        self.assertIn('baseline promotion must start with the pinned read-only promote-guard',
                      ci_workflow_findings(*sources))
        values, _, called = self.run_resolver(None, raw_json='[' * 100_000,
                                              workflow=changed, expected_code=1)
        self.assertEqual(values, {})
        self.assertTrue(called)

    def test_resolver_crash_propagates_its_own_exit_without_authorization(self):
        workflow = (ROOT / CI_SOURCES[2]).read_text()
        changed = in_step(workflow, 'promote-guard', 'Resolve the merged PR',
                          '          set -euo pipefail\n',
                          '          set -euo pipefail\n          exit 37\n')
        sources = [(ROOT / path).read_text() for path in CI_SOURCES]
        sources[2] = changed
        self.assertIn('baseline promotion must start with the pinned read-only promote-guard',
                      ci_workflow_findings(*sources))
        record = self.resolver_record([[self.merged_pr()]], workflow=changed,
                                       authorize=True, expected_code=37)
        self.assertEqual(record['resolver'].returncode, 37)
        self.assertEqual(record['values'], {})
        self.assertEqual(record['authorized'], '')
        self.assertIsNone(record['authorization'])
        self.assertEqual(record['lookup'], '')


class CanonAuthz(unittest.TestCase):
    def test_real_workflow_scripts_admit_our_events_and_refuse_untrusted_identity(self):
        paths = (*CI_SOURCES[:2], '.github/workflows/release-ruleset-probe.yml')
        scripts = []
        for path in paths:
            workflow = (ROOT / path).read_text()
            self.assertIn('authz', _jobs(workflow), f'{path} must authorize before repository code')
            scripts.append(job_script(workflow, 'authz'))
        for script in scripts[1:]:
            self.assertEqual(scripts[0], script)
        base = {'EVENT': 'pull_request', 'REPO': 'owner/engine', 'HEAD_REPO': 'owner/engine',
                'HEAD_IS_FORK': 'false', 'ASSOCIATION': 'MEMBER', 'PR_AUTHOR': 'member',
                'WR_HEAD_REPO': '', 'WR_ACTOR': '', 'PERMISSION': 'none', 'LOOKUP_EXIT': '0',
                'ALLOWED_BOTS': 'dependabot[bot] pineforge-app[bot]'}
        cases = [
            ({}, True, False),
            ({'PR_AUTHOR': 'dependabot[bot]', 'ASSOCIATION': 'NONE'}, True, False),
            ({'PR_AUTHOR': 'pineforge-app[bot]', 'ASSOCIATION': 'NONE'}, True, False),
            ({'HEAD_REPO': 'outside/engine'}, False, False),
            ({'HEAD_IS_FORK': 'true'}, False, False),
            ({'ASSOCIATION': 'NONE', 'PR_AUTHOR': 'outsider'}, False, True),
            ({'ASSOCIATION': 'NONE', 'PR_AUTHOR': 'other[bot]'}, False, True),
            ({'EVENT': 'pull_request_target'}, False, False),
            ({'EVENT': 'push'}, True, False),
            ({'EVENT': 'workflow_dispatch'}, True, False),
        ]
        for permission in ('admin', 'maintain', 'write', 'read', 'triage', ''):
            cases.append(({'ASSOCIATION': 'CONTRIBUTOR', 'PERMISSION': permission},
                          permission in ('admin', 'maintain', 'write'), True))
        cases.append(({'ASSOCIATION': 'CONTRIBUTOR', 'LOOKUP_EXIT': '1'}, False, True))
        workflow_run = {'EVENT': 'workflow_run', 'WR_HEAD_REPO': 'owner/engine', 'WR_ACTOR': 'rerunner'}
        for change, allowed, lookup in (
                ({'WR_HEAD_REPO': 'outside/engine'}, False, False),
                ({'WR_HEAD_REPO': ''}, False, False),
                ({'WR_ACTOR': ''}, False, False),
                ({'WR_ACTOR': 'pineforge-app[bot]'}, True, False),
                ({'WR_ACTOR': 'pineforge-ci-dispatcher[bot]'}, True, False),
                ({'WR_ACTOR': 'dependabot[bot]', 'PERMISSION': 'write'}, False, False),
                ({'WR_ACTOR': 'github-actions[bot]', 'PERMISSION': 'write'}, False, False),
                ({'PERMISSION': 'admin'}, True, True),
                ({'PERMISSION': 'maintain'}, True, True),
                ({'PERMISSION': 'write'}, True, True),
                ({'PERMISSION': 'read'}, False, True),
                ({'PERMISSION': ''}, False, True),
                ({'PERMISSION': 'write', 'LOOKUP_EXIT': '1'}, False, True)):
            cases.append(({**workflow_run, **change}, allowed, lookup))
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            gh = root / 'gh'
            gh.write_text('#!' + sys.executable + '\n'
                'import os, pathlib, sys\n'
                'actor = os.environ["WR_ACTOR"] if os.environ["EVENT"] == "workflow_run" else os.environ["PR_AUTHOR"]\n'
                'expected = ["api", "repos/" + os.environ["REPO"] + "/collaborators/" + actor + "/permission", "--jq", ".permission"]\n'
                'if sys.argv[1:] != expected: raise SystemExit(2)\n'
                'with pathlib.Path(os.environ["LOOKUP_LOG"]).open("a") as log: log.write(actor + "\\n")\n'
                'print(os.environ["PERMISSION"])\n'
                'raise SystemExit(int(os.environ["LOOKUP_EXIT"]))\n')
            gh.chmod(0o755)
            for index, script in enumerate(scripts):
                for case, (change, allowed, lookup) in enumerate(cases):
                    with self.subTest(workflow=paths[index], identity=change):
                        log = root / f'lookup-{index}-{case}'
                        env = {**os.environ, **base, **change, 'LOOKUP_LOG': str(log),
                               'GITHUB_STEP_SUMMARY': str(root / f'summary-{index}-{case}'),
                               'PATH': str(root) + os.pathsep + os.environ.get('PATH', '')}
                        ran = subprocess.run(['bash', '-eu', '-c', script], env=env,
                                             text=True, capture_output=True)
                        self.assertEqual(ran.returncode == 0, allowed, ran.stdout + ran.stderr)
                        self.assertEqual(log.exists(), lookup, ran.stdout + ran.stderr)
                # Disabling fail must flip a refused fork verdict, proving that
                # the cases exercise the shell rather than just a source digest.
                mutant = script.replace('exit 1; }', ':; }', 1)
                self.assertNotEqual(mutant, script)
                env = {**os.environ, **base, 'HEAD_IS_FORK': 'true',
                       'GITHUB_STEP_SUMMARY': str(root / f'mutant-{index}')}
                before = subprocess.run(['bash', '-eu', '-c', script], env=env, capture_output=True)
                after = subprocess.run(['bash', '-eu', '-c', mutant], env=env, capture_output=True)
                self.assertNotEqual(before.returncode == 0, after.returncode == 0)


class ActionlintRunnerLabels(unittest.TestCase):
    def test_actionlint_runner_labels_reads_gke_scalar_label(self):
        workflow = self.tree / '.github/workflows/gke-label.yml'
        workflow.write_text(
            'on: workflow_dispatch\njobs:\n  inspect:\n'
            '    runs-on: gke-unknown\n'
            '    steps:\n      - run: "true"\n')
        code, output = self.runner_labels()
        self.assertEqual(code, 1, output)
        self.assertIn('gke-label.yml job inspect: label "gke-unknown" is not declared '
                      'in .github/actionlint.yaml', output.splitlines())

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.tree = Path(directory.name)
        shutil.copytree(ROOT / 'scripts', self.tree / 'scripts',
                        ignore=shutil.ignore_patterns('__pycache__', '*.pyc'))
        shutil.copytree(ROOT / '.github/workflows', self.tree / '.github/workflows')
        self.config = self.tree / '.github/actionlint.yaml'
        shutil.copyfile(ROOT / '.github/actionlint.yaml', self.config)

    def runner_labels(self, tree=None):
        tree = self.tree if tree is None else tree
        # Exercise the actual preflight stage, including config reads and
        # workflow discovery, without requiring actionlint in CTest hosts.
        argv = {entry[0]: entry[1] for entry in check_commands(tree)}['actionlint-runner-labels']
        result = subprocess.run(argv, cwd=tree, capture_output=True, text=True)
        return result.returncode, result.stdout + result.stderr

    def test_actionlint_runner_labels_accepts_real_tree(self):
        code, output = self.runner_labels(ROOT)
        self.assertEqual(code, 0, output)
        self.assertIn('all literal self-hosted labels declared', output)

    def test_pr_arm64_label_is_declared_and_unlisted_label_is_refused(self):
        workflow = self.tree / '.github/workflows/gke-pr.yml'
        announce_compare_fixture_paths(
            self.tree / 'scripts/ci_preflight.py', self.config,
            *sorted((self.tree / '.github/workflows').glob('*')))
        original = workflow.read_text()
        self.assertIn('build-arm', _jobs(original))
        code, output = self.runner_labels()
        self.assertEqual(code, 0, output)
        # The hosted arm64 image needs no declaration; an unlisted custom label does.
        self.assertNotIn(f'    - {HOSTED_ARM}\n', self.config.read_text())
        changed = in_job(original, 'build-arm', runner_declaration(HOSTED_ARM),
                         runner_declaration('gke-unlisted-arm64'))
        self.assertNotEqual(changed, original)
        workflow.write_text(changed)
        code, output = self.runner_labels()
        self.assertEqual(code, 1, output)
        self.assertIn(
            'gke-pr.yml job build-arm: label "gke-unlisted-arm64" is not declared '
            'in .github/actionlint.yaml', output.splitlines())

    def test_retired_light_scalar_labels_are_undeclared_and_hosted_needs_none(self):
        # The light GKE labels left the declaration list with the hosted migration:
        # a workflow naming one is refused, while the hosted image needs no entry.
        original = self.config.read_text()
        workflow = self.tree / '.github/workflows/light-label.yml'
        for label in (GKE_2, GKE_4):
            with self.subTest(label=label):
                self.assertNotIn(f'    - {label}\n', original)
                workflow.write_text(
                    'on: workflow_dispatch\njobs:\n  inspect:\n'
                    + runner_declaration(label) + '    steps:\n      - run: git --version\n')
                code, output = self.runner_labels()
                self.assertEqual(code, 1, output)
                self.assertIn(f'light-label.yml job inspect: label "{label}" is not declared '
                              'in .github/actionlint.yaml', output.splitlines())
        for label in (HOSTED_X86, HOSTED_ARM):
            with self.subTest(label=label):
                workflow.write_text(
                    'on: workflow_dispatch\njobs:\n  inspect:\n'
                    + runner_declaration(label) + '    steps:\n      - run: git --version\n')
                code, output = self.runner_labels()
                self.assertEqual(code, 0, output)
        self.config.write_text(original)

    def test_actionlint_runner_labels_accepts_retained_fleets_and_refuses_retired_pr_route(self):
        workflow = self.tree / '.github/workflows/gcp-labels.yml'
        announce_compare_fixture_paths(
            self.tree / 'scripts/ci_preflight.py', self.config, workflow,
            *sorted((self.tree / '.github/workflows').glob('*')))
        original_config = self.config.read_text()
        # expectation corrected: one shipped protected label -> none, because
        # Option C moves the x86 build hosted. Synthetic declarations below
        # continue to exercise the label reader's positive/negative controls.
        self.assertNotIn(f'    - {GKP_OD_PREBUILT}\n', original_config)
        declared = original_config.replace('  labels: []\n',
                                           f'  labels:\n    - {GKP_OD_PREBUILT}\n')
        for label in (GKP_OD_4, GKP_2, GKP_4, GKP_PREBUILT, GKE_2):
            self.assertNotIn(f'    - {label}\n', original_config)
        workflow.write_text(
            'on: workflow_dispatch\njobs:\n  post:\n'
            '    runs-on: gke-2cpu-4gb-amd64\n'
            '    steps:\n      - run: "true"\n'
            '  main:\n'
            '    runs-on: gkp-2cpu-4gb-amd64\n'
            '    steps:\n      - run: "true"\n'
            '  prebuilt:\n'
            '    runs-on: gkp-16cpu-32gb-amd64-128gb\n'
            '    steps:\n      - run: "true"\n')
        code, output = self.runner_labels()
        self.assertEqual(code, 1, output)
        for job, label in (('post', GKE_2), ('main', GKP_2), ('prebuilt', GKP_PREBUILT)):
            self.assertIn(f'gcp-labels.yml job {job}: label "{label}" is not declared '
                          'in .github/actionlint.yaml', output.splitlines())
        # A declared synthetic label passes; an undeclared release label refuses.
        workflow.write_text(
            'on: workflow_dispatch\njobs:\n  main:\n'
            f'    runs-on: {GKP_OD_4}\n'
            '    steps:\n      - run: "true"\n')
        code, output = self.runner_labels()
        self.assertEqual(code, 1, output)
        self.assertIn(f'gcp-labels.yml job main: label "{GKP_OD_4}" is not declared '
                      'in .github/actionlint.yaml', output.splitlines())
        workflow.write_text(
            'on: workflow_dispatch\njobs:\n  prebuilt:\n'
            f'    runs-on: {GKP_OD_PREBUILT}\n'
            '    steps:\n      - run: "true"\n')
        self.config.write_text(declared)
        code, output = self.runner_labels()
        self.assertEqual(code, 0, output)
        # Keep a valid non-empty label list so this tests an undeclared label.
        self.config.write_text(declared.replace(
            f'    - {GKP_OD_PREBUILT}\n', '    - gkp-unused-declared-label\n', 1))
        code, output = self.runner_labels()
        self.assertEqual(code, 1, output)
        self.assertIn(f'gcp-labels.yml job prebuilt: label "{GKP_OD_PREBUILT}" is not declared '
                      'in .github/actionlint.yaml', output.splitlines())
        self.config.write_text(original_config)
        admitted = self.tree / '.github/workflows/gke-pr.yml'
        original = admitted.read_text()
        changed = in_job(original, 'corpus-parity-subset', runner_declaration(HOSTED_X86),
                         runner_declaration(LEGACY_PR_RUNNER))
        self.assertNotEqual(changed, original)
        admitted.write_text(changed)
        code, output = self.runner_labels()
        self.assertEqual(code, 1, output)
        self.assertIn('gke-pr.yml job corpus-parity-subset: label "pf-gcp-pr" is not declared '
                      'in .github/actionlint.yaml', output.splitlines())

    def test_actionlint_runner_labels_requires_each_larger_hosted_label(self):
        original = self.config.read_text()
        for label in ('pf-linux-x64-16', 'pf-linux-x64-32', 'pf-linux-x64-64'):
            with self.subTest(label=label):
                workflow = self.tree / '.github/workflows/larger-label.yml'
                workflow.write_text(
                    'on: workflow_dispatch\njobs:\n  inspect:\n'
                    f'    runs-on: {label}\n    steps:\n      - run: "true"\n')
                self.assertNotIn(f'    - {label}\n', original)
                self.config.write_text(original)
                code, output = self.runner_labels()
                self.assertEqual(code, 1, output)
                self.assertIn(f'larger-label.yml job inspect: label "{label}" is not declared '
                              'in .github/actionlint.yaml', output.splitlines())
                # Config declaration still governs the linter's label inventory;
                # runner_findings independently refuses paid labels everywhere.
                self.config.write_text(original.replace('  labels: []\n',
                                                        f'  labels:\n    - {label}\n'))
                code, output = self.runner_labels()
                self.assertEqual(code, 0, output)
        self.config.write_text(original)

    def test_actionlint_runner_labels_requires_config(self):
        self.config.unlink()
        code, output = self.runner_labels()
        self.assertNotEqual(code, 0, output)
        self.assertIn('.github/actionlint.yaml: cannot read config:', output)
        self.assertIn('No such file or directory', output)

    def test_actionlint_runner_labels_rejects_removed_label(self):
        original = self.config.read_text()
        self.assertIn('  labels: []\n', original)
        workflow = self.tree / '.github/workflows/removed-label.yml'
        workflow.write_text('on: workflow_dispatch\njobs:\n  inspect:\n'
                            f'    runs-on: {GKP_OD_PREBUILT}\n'
                            '    steps:\n      - run: "true"\n')
        declared = original.replace('  labels: []\n',
                                    f'  labels:\n    - {GKP_OD_PREBUILT}\n')
        self.config.write_text(declared)
        code, output = self.runner_labels()
        self.assertEqual(code, 0, output)
        self.config.write_text(original)
        code, output = self.runner_labels()
        self.assertEqual(code, 1, output)
        self.assertIn(f'removed-label.yml job inspect: label "{GKP_OD_PREBUILT}" '
                      'is not declared in .github/actionlint.yaml', output.splitlines())

    def test_actionlint_runner_labels_rejects_new_literal_label(self):
        for suffix in ('.yml', '.yaml'):
            with self.subTest(suffix=suffix):
                workflow = self.tree / f'.github/workflows/undeclared{suffix}'
                workflow.write_text(
                    'on: workflow_dispatch\njobs:\n  undeclared:\n'
                    '    runs-on: ["self-hosted", "pf-gcp-undeclared"]\n'
                    '    steps:\n      - run: "true"\n')
                code, output = self.runner_labels()
                self.assertNotEqual(code, 0, output)
                self.assertIn(workflow.name + ' job undeclared: label "pf-gcp-undeclared" is not declared '
                              'in .github/actionlint.yaml', output.splitlines())
                workflow.unlink()

    def test_actionlint_runner_labels_rejects_unparseable_config(self):
        for config in ('self-hosted-runner: [\n',
                       'self-hosted-runner:\n  labels:\n',
                       'self-hosted-runner:\n  labels: [] trailing\n',
                       'self-hosted-runner:\n  labels: pf-gcp-pr\n'):
            with self.subTest(config=config):
                self.config.write_text(config)
                code, output = self.runner_labels()
                self.assertNotEqual(code, 0, output)
                self.assertIn('.github/actionlint.yaml: cannot parse config: expected '
                              'self-hosted-runner.labels as a block list of literal labels',
                              output.splitlines())


class PinnedLiveCurl(unittest.TestCase):
    def test_trusted_cache_rule_reads_fetched_paths_and_both_step_forms(self):
        for name in ('ci-post.yml', 'native-live.yml'):
            original = (ROOT / '.github/workflows' / name).read_text()
            self.assertEqual(ci_preflight.trusted_cache_findings({name: original}), [])
            for reference in ('actions/cache/restore', 'actions/cache/save', 'actions/cache'):
                for step in (f'      - uses: {reference}@0057852bfaa89a56745cba8c7296529d2fc39830\n',
                             '      - name: Reintroduced cache\n'
                             f'        uses: {reference}@0057852bfaa89a56745cba8c7296529d2fc39830\n'):
                    changed = original.replace('    steps:\n', '    steps:\n' + step, 1)
                    self.assertNotEqual(changed, original)
                    expected = [name + ': trusted workflow must not restore or save an Actions cache']
                    self.assertEqual(ci_preflight.trusted_cache_findings({name: changed}), expected)
                    self.assertEqual(ci_preflight.trusted_cache_findings(
                        {'.github/workflows/' + name: changed}), expected)

    def test_all_live_profiles_use_the_shared_pinned_dependency(self):
        # ci-post's kernel-only leg, the other user of the pinned libcurl, is gone
        # (every CI round fits 15 minutes; the kernel profile runs in the lab's
        # verify): native-live.yml (dispatch only now) holds every live profile left.
        native_jobs = _jobs((ROOT / CI_SOURCES[1]).read_text())
        for job in (native_jobs['native-live'], native_jobs['native-live-shards']):
            self.assertIn('uses: ./.github/actions/setup-live-curl', job)
            self.assertNotIn('steps.curl-deps.outputs.cache-hit', job)
            self.assertNotIn('libcurl4-openssl-dev', job)
            for line in job.splitlines():
                if 'run: python3 scripts/ci_verify.py ' in line:
                    self.assertIn('--curl-dir "${{ steps.curl-deps.outputs.curl-dir }}"', line)
        action = (ROOT / '.github/actions/setup-live-curl/action.yml').read_text()
        self.assertIn('bash scripts/build_live_curl.sh --metadata', action)
        self.assertNotIn('actions/cache', action)
        self.assertNotIn('cache-hit:', action)
        self.assertNotIn('steps.curl-cache', action)
        self.assertIn('CURL_CACHE_HIT: "false"', action)
        self.assertIn('value: ${{ steps.dependencies.outputs.curl-dir }}', action)
        self.assertIn('bash scripts/build_live_curl.sh build-native-deps 4', action)

    def test_curl_cache_is_refused_by_both_contract_entries(self):
        native = (ROOT / CI_SOURCES[1]).read_text()
        action_path = '.github/actions/setup-live-curl/action.yml'
        action = (ROOT / action_path).read_text()
        self.assertEqual(native_workflow_findings(native, action), [])
        mutations = {}
        for reference in ('actions/cache/restore', 'actions/cache/save', 'actions/cache'):
            changed = action.replace(
                '    - name: Build pinned WebSocket-enabled libcurl\n',
                '    - name: Reintroduced dependency cache\n'
                f'      uses: {reference}@0057852bfaa89a56745cba8c7296529d2fc39830\n'
                '      with:\n        path: build-native-deps/curl-install\n'
                '        key: curl-shared\n'
                '    - name: Build pinned WebSocket-enabled libcurl\n', 1)
            self.assertNotEqual(changed, action)
            self.assertIn('pinned curl must build cold without an Actions cache',
                          native_workflow_findings(native, changed))
            mutations[reference] = changed
        with tempfile.TemporaryDirectory() as directory:
            tree = Path(directory)
            for relative in ('.github/workflows/gke-pr.yml', action_path):
                target = tree / relative
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_text((ROOT / relative).read_text())
            self.assertEqual(admit_rule_findings(tree, run_actionlint=False), [])
            for reference, changed in mutations.items():
                with self.subTest(reference=reference):
                    (tree / action_path).write_text(changed)
                    self.assertIn(
                        action_path + ': trusted workflow must not restore or save an Actions cache',
                        admit_rule_findings(tree, run_actionlint=False))

    def test_shared_curl_pin_and_websocket_build_flags(self):
        script = ROOT / 'scripts/build_live_curl.sh'
        result = subprocess.run(['bash', str(script), '--metadata'],
                                check=True, capture_output=True, text=True)
        self.assertEqual(result.stdout, 'version=8.14.1\nsha256='
                         'f4619a1e2474c4bbfedc88a7c2191209c8334b48fa1f4e53fd584cc12e9120dd\n')
        build = script.read_text()
        self.assertIn('sha256sum -c -', build)
        self.assertIn('-DENABLE_WEBSOCKETS=ON', build)
        self.assertIn('-DBUILD_STATIC_LIBS=ON', build)
        self.assertIn('-DCURL_USE_OPENSSL=ON', build)


class HostedNativeProfiles(unittest.TestCase):
    def workflow(self):
        return (ROOT / '.github/workflows/native-live.yml').read_text()

    def test_native_matrix_needs_both_rows(self):
        native = self.workflow()
        job = _jobs(native)['native-live']
        rows = [
            {'profile': 'live-sanitizers', 'build_dir': 'build-live-sanitizers',
             'runner': HOSTED_X86},
            {'profile': 'live-tsan', 'build_dir': 'build-live-tsan',
             'runner': HOSTED_X86},
        ]
        self.assertEqual(ci_preflight._job_values(job, 'runs-on', unquote=False), [NATIVE_RUNNER])
        self.assertEqual(ci_preflight._matrix_rows(job), rows)
        self.assertEqual(ci_preflight.runner_findings({'native-live.yml': native}), [])
        self.assertEqual(native_workflow_findings(native), [])
        for name in ('native-live.yml', '.github/workflows/native-live.yml'):
            self.assertEqual(admit_yaml_findings({name: native}), [])

        mutations = []
        for row in rows:
            runner = f"            runner: {row['runner']}\n"
            block = (f"          - profile: {row['profile']}\n"
                     f"            build_dir: {row['build_dir']}\n" + runner)
            # Both rows carry the same hosted runner line, so every runner mutation is
            # anchored on its own row's block instead of the first matching line.
            mutations.extend(((block, ''), (block, block * 2),
                              (block, block.replace(runner, ''))))
            for wrong in (GKE_16, GKE_ARM, HOSTED_ARM, 'ubuntu-latest', 'ubuntu-22.04',
                          GKE_16_128 if row['profile'] == 'live-sanitizers' else GKE_16_256,
                          'gke-16cpu-32gb-amd64-512gb', '${{ inputs.runner }}',
                          f"'{row['runner']}'", f"[{row['runner']}]"):
                mutations.append((block, block.replace(runner, f'            runner: {wrong}\n')))
        mutations.extend((
            ('      matrix:\n', '      matrix:\n        replica: [1, 2]\n'),
            ('build_dir: build-live-tsan', 'build_dir: build-live-sanitizers'),
            ('fail-fast: false', 'fail-fast: true'),
        ))
        strategy = '\n'.join(ci_preflight._job_block(job, 'strategy')) + '\n'
        mutations.append((strategy, strategy * 2))
        for runner in (GKE_16, GKE_16_128, GKE_16_256, f"'{NATIVE_RUNNER}'",
                       '["self-hosted", "${{ matrix.runner }}"]',
                       '${{ fromJSON(matrix.runner) }}'):
            mutations.append((runner_declaration(NATIVE_RUNNER), runner_declaration(runner)))
        for before, after in mutations:
            with self.subTest(before=before, after=after):
                changed = in_job(native, 'native-live', before, after)
                self.assertNotEqual(changed, native)
                self.assertIn('native-live.yml job native-live must keep exactly '
                              'the pinned native profile runner matrix',
                              ci_preflight.runner_findings({'native-live.yml': changed}))
                self.assertIn('native-live must run both independent sanitizer profiles with fail-fast false, '
                              'the platform job maximum and no per-run budget',
                              native_workflow_findings(changed))
                if before != runner_declaration(NATIVE_RUNNER):
                    for name in ('native-live.yml', '.github/workflows/native-live.yml'):
                        findings = admit_yaml_findings({name: changed})
                        self.assertTrue(any('every runs-on must be a literal value' in finding
                                            for finding in findings), findings)

    def test_native_matrix_scoped_to_job(self):
        native = self.workflow()
        copied = native + '\n  extra:' + _jobs(native)['native-live']
        for name, workflow in (('native-live.yml', copied),
                               ('.github/workflows/native-live.yml', copied),
                               ('other.yml', native), ('.github/workflows/other.yml', native)):
            with self.subTest(workflow=name):
                findings = admit_yaml_findings({name: workflow})
                self.assertTrue(any('every runs-on must be a literal value' in finding
                                    for finding in findings), findings)
                self.assertTrue(ci_preflight.runner_findings({Path(name).name: workflow}))

    def test_native_sized_labels_counted(self):
        # The native profile rows run on the hosted image, so replicating the native
        # call never adds to a GKE label count. A retired GKE label on a direct job is
        # still counted, with the same cap of 8 instances per label.
        leaf = 'on: workflow_call\njobs:\n  native-live:' + _jobs(self.workflow())['native-live']
        for count in (8, 9):
            caller = ('on: workflow_dispatch\njobs:\n  native-live:\n'
                      '    strategy:\n      matrix:\n        replica: ['
                      + ', '.join(str(i) for i in range(count)) + ']\n'
                      '    uses: ./.github/workflows/native-live.yml\n')
            with self.subTest(replicas=count):
                self.assertEqual(ci_preflight._gke_cap_findings(
                    {'ci-post.yml': caller, 'native-live.yml': leaf}), [])
        for label in (GKE_16_128, GKE_16_256):
            for count in (8, 9):
                caller = ('on: workflow_dispatch\njobs:\n  direct:\n'
                          + runner_declaration(label)
                          + '    strategy:\n      matrix:\n        replica: ['
                          + ', '.join(str(i) for i in range(count)) + ']\n'
                          '    steps:\n      - run: "true"\n  native-live:\n'
                          '    uses: ./.github/workflows/native-live.yml\n')
                with self.subTest(label=label, direct=count):
                    self.assertEqual(ci_preflight._gke_cap_findings(
                        {'ci-post.yml': caller, 'native-live.yml': leaf}),
                        [] if count == 8 else [
                            f'ci-post.yml GKE label {label} expands to 9 jobs; cap is 8'])

    def test_native_jobs_have_exact_hosted_pins_without_fleet_metadata(self):
        native = self.workflow()
        jobs = _jobs(native)
        pins = NATIVE_HOSTED_RUNNERS
        self.assertEqual(ci_preflight.HOSTED_JOB_RUNNERS['native-live.yml'], pins)
        self.assertEqual(ci_preflight.runner_findings({'native-live.yml': native}), [])
        for job, label in pins.items():
            with self.subTest(job=job):
                self.assertEqual(ci_preflight._job_values(jobs.get(job, ''), 'runs-on'), [label])
                self.assertNotIn('PF_CI_LABELS', jobs.get(job, ''))
                for replacement in (LEGACY_PR_RUNNER, GKE_8, GKE_4, GKE_16_128, GKP_2, RELEASE_RUNNER,
                                    'pf-linux-x64-16', 'pf-linux-x64-32', 'pf-linux-x64-64',
                                    'ubuntu-24.04', 'ubuntu-latest', 'ubuntu-22.04', HOSTED_ARM):
                    if replacement == label:
                        continue  # The exact pin itself is not a mutation.
                    changed = in_job(native, job, runner_declaration(label),
                                     f'    runs-on: {replacement}\n')
                    self.assertNotEqual(changed, native)
                    self.assertIn(f'native-live.yml job {job} must run on {label}',
                                  ci_preflight.runner_findings({'native-live.yml': changed}))
                for scope in (None, job):
                    before = '\nenv:\n' if scope is None else '\n    env:\n'
                    if scope is None:
                        after = before + f"  PF_CI_LABELS: '{POST_RUNNER}'\n"
                        changed = native.replace(before, after, 1)
                    elif before in jobs[job]:
                        changed = in_job(native, job, before,
                                         before + f"      PF_CI_LABELS: '{POST_RUNNER}'\n")
                    else:
                        changed = in_job(native, job, '    steps:\n',
                                         f"    env:\n      PF_CI_LABELS: '{POST_RUNNER}'\n    steps:\n")
                    self.assertNotEqual(changed, native)
                    self.assertIn(f'native-live.yml job {job} must not set PF_CI_LABELS '
                                  'on a pinned verification job',
                                  ci_preflight.runner_findings({'native-live.yml': changed}))

    def test_native_shard_matrix_matches_the_command_denominator(self):
        native = self.workflow()
        jobs = _jobs(native)
        self.assertIn('native-live-shards', jobs, 'native needs four explicit shard cells')
        shard_job = jobs['native-live-shards']
        shards = re.search(r'(?m)^        shard: \[([0-9, ]+)\]$', shard_job)
        self.assertIsNotNone(shards, 'the native shard inventory must be readable')
        indices = [int(value.strip()) for value in shards[1].split(',')]
        denominator = re.search(r'--ctest-shard \$\{\{ matrix.shard \}\}/([0-9]+)', shard_job)
        self.assertIsNotNone(denominator, 'native must pass its matrix index to ci_verify')
        self.assertEqual(int(denominator[1]), 4)
        self.assertEqual(indices, list(range(1, int(denominator[1]) + 1)))
        self.assertNotIn('--ctest-shard', jobs['native-live'])
        finding = 'native-live-shards must run exactly native shards 1..4 with fail-fast false'
        for before, after in (
                ('shard: [1, 2, 3, 4]', 'shard: [1, 2, 3]'),
                ('shard: [1, 2, 3, 4]', 'shard: [1, 2, 3, 3]'),
                ('shard: [1, 2, 3, 4]', 'shard: [1, 2, 3, 4, 5]'),
                ('fail-fast: false', 'fail-fast: true')):
            with self.subTest(after=after):
                changed = in_job(native, 'native-live-shards', before, after)
                self.assertNotEqual(changed, native)
                self.assertIn(finding, native_workflow_findings(changed))
        changed = in_job(native, 'native-live-shards',
                         '--ctest-shard ${{ matrix.shard }}/4',
                         '--ctest-shard ${{ matrix.shard }}/3')
        self.assertIn('native-live-shards must verify each full profile with no step deadline or timeout flag and '
                      'native-only PR exclusion', native_workflow_findings(changed))

    def test_native_larger_labels_are_not_workflow_wide_exceptions(self):
        native = self.workflow()
        finding = 'native-live.yml must not use larger-runner labels; use the GCP fleet or hosted exceptions'
        for label in ('pf-linux-x64-16', 'pf-linux-x64-32', 'pf-linux-x64-64'):
            with self.subTest(label=label):
                changed = native + f'\n  unrelated:\n    runs-on: {label}\n    steps:\n      - run: "true"\n'
                self.assertIn(finding, ci_preflight.runner_findings({'native-live.yml': changed}))
                changed = native.replace('\nenv:\n', f'\nenv:\n  UNPINNED_RUNNER: {label}\n', 1)
                self.assertIn(finding, ci_preflight.runner_findings({'native-live.yml': changed}))
        swapped = in_job(native, 'native-live', runner_declaration(NATIVE_RUNNER),
                         '    runs-on: pf-linux-x64-16\n')
        self.assertNotEqual(swapped, native)
        self.assertIn(finding, ci_preflight.runner_findings({'native-live.yml': swapped}))
        for job, label in (('native-live', 'pf-linux-x64-64'),
                           ('native-live-shards', 'pf-linux-x64-16')):
            changed = in_job(native, job, '\n    env:\n',
                             f'\n    env:\n      UNPINNED_RUNNER: {label}\n')
            self.assertIn(finding, ci_preflight.runner_findings({'native-live.yml': changed}))
        caller = ('on: pull_request\njobs:\n  call:\n'
                  '    uses: ./.github/workflows/native-live.yml\n')
        findings = ci_preflight.runner_findings({'caller.yml': caller, 'native-live.yml': swapped})
        self.assertIn(finding, findings)
        self.assertIn('native-live.yml must split pull_request and post-merge events '
                      'into separate workflows', findings)

    def test_actionlint_declares_all_three_larger_x64_labels(self):
        config = (ROOT / '.github/actionlint.yaml').read_text()
        for label in ('pf-linux-x64-16', 'pf-linux-x64-32', 'pf-linux-x64-64'):
            with self.subTest(label=label):
                self.assertEqual(config.splitlines().count(f'    - {label}'), 0)

    def test_native_aggregate_requires_each_shard_result_and_keeps_its_check_name(self):
        native = self.workflow()
        aggregate = _jobs(native).get('native-live-native', '')
        self.assertEqual(ci_preflight._job_values(aggregate, 'name'), ['native-live (native)'])
        self.assertEqual(ci_preflight._needs(aggregate), ['authz', 'native-live-shards'])
        self.assertEqual(ci_preflight._job_values(aggregate, 'if'), ['always()'])
        script = job_script(native, 'native-live-native', 'Require every native shard to have passed')
        valid = {'AUTHZ_RESULT': 'success', 'SHARDS_RESULT': 'success',
                 **{f'SHARD_{index}_RESULT': 'success' for index in range(1, 5)}}
        for field in valid:
            for result in ('success', 'failure', 'cancelled', 'skipped', ''):
                with self.subTest(field=field, result=result):
                    ran = subprocess.run(['bash', '-e', '-c', script], capture_output=True,
                                         env={**os.environ, **valid, field: result})
                    self.assertEqual(ran.returncode, 0 if result == 'success' else 1, ran.stdout)
        finding = 'native-live-native must fail unless all four native shard proofs succeed'
        for index in range(1, 5):
            for before, after in (
                    (f'          SHARD_{index}_RESULT: ${{{{ needs.native-live-shards.outputs.shard_{index} }}}}',
                     f'          SHARD_{index}_RESULT: success'),
                    (f'          test "$SHARD_{index}_RESULT" = success', '          true')):
                changed = in_job(native, 'native-live-native', before, after)
                self.assertNotEqual(changed, native)
                self.assertIn(finding, native_workflow_findings(changed))
        for job, before, after, expected in (
                ('native-live-native', '    if: always()', '    if: success()', finding),
                ('native-live-native', '    needs: [authz, native-live-shards]', '    needs: [authz]', finding),
                ('native-live-gate', '    needs: [authz, native-live, native-live-native]',
                 '    needs: [authz, native-live]', 'native-live-gate must fail unless every profile succeeds'),
                ('native-live-gate', '          test "$NATIVE_RESULT" = success', '          true',
                 'native-live-gate must fail unless every profile succeeds')):
            changed = in_job(native, job, before, after)
            self.assertNotEqual(changed, native)
            self.assertIn(expected, native_workflow_findings(changed))

    def test_native_shard_proofs_read_the_verifiers_own_summary(self):
        native = self.workflow()
        shard_job = _jobs(native).get('native-live-shards', '')
        self.assertIn('id: shard-proof', shard_job, 'each shard needs its own verifier proof')
        script = job_script(native, 'native-live-shards', 'Record native shard proof')
        valid = {'profile': 'native', 'status': 'passed', 'exitCode': 0, 'failures': [],
                 'ctestShard': {'index': 1, 'count': 4}}
        cases = [(valid, True), ({**valid, 'status': 'failed'}, False),
                 ({**valid, 'exitCode': 1}, False), ({**valid, 'exitCode': False}, False),
                 ({**valid, 'profile': 'release'}, False), ({**valid, 'failures': ['ctest']}, False),
                 ({**valid, 'ctestShard': {'index': 2, 'count': 4}}, False),
                 ({**valid, 'ctestShard': {'index': 1, 'count': 3}}, False),
                 ({}, False), ('deliberately malformed JSON', False), (None, False)]
        for summary, passes in cases:
            with self.subTest(summary=summary), tempfile.TemporaryDirectory() as directory:
                tree = Path(directory)
                (tree / 'build-live').mkdir()
                if summary is not None:
                    (tree / 'build-live/ci-summary.json').write_text(
                        summary if isinstance(summary, str) else json.dumps(summary))
                output = tree / 'github-output'
                ran = subprocess.run([sys.executable, '-c', script], capture_output=True, cwd=tree,
                                     env={**os.environ, 'SHARD_INDEX': '1', 'GITHUB_OUTPUT': str(output)})
                self.assertEqual(ran.returncode == 0, passes, ran.stderr)
                self.assertEqual(output.read_text() if output.exists() else '',
                                 'shard_1=success\n' if passes else '')
        finding = ('native-live-shards must publish each successful verifier summary '
                   'under its own shard output')
        for index in range(1, 5):
            before = f'      shard_{index}: ${{{{ steps.shard-proof.outputs.shard_{index} }}}}\n'
            changed = in_job(native, 'native-live-shards', before, '')
            self.assertIn(finding, native_workflow_findings(changed))
        for before, after in (
                ('shell: python', 'shell: bash'),
                ('summary = json.loads(source.read_text())', 'summary = {}'),
                ('summary.get("status") != "passed"', 'False'),
                ('raise SystemExit("native shard summary did not pass")', 'pass')):
            changed = in_job(native, 'native-live-shards', before, after)
            self.assertNotEqual(changed, native)
            self.assertIn(finding, native_workflow_findings(changed))

    def test_native_shard_builds_cold_and_diagnostic_names_are_distinct(self):
        native = self.workflow()
        shard_job = _jobs(native).get('native-live-shards', '')
        self.assertNotIn('actions/cache', shard_job)
        self.assertIn('name: ci-diagnostics-native-live-${{ matrix.profile }}-${{ matrix.shard }}of4', shard_job)
        for before, after, finding in (
                ('    steps:\n', '    steps:\n'
                 '      - uses: actions/cache/restore@0057852bfaa89a56745cba8c7296529d2fc39830\n',
                 'native-live-shards must build cold without an Actions cache'),
                ('-${{ matrix.shard }}of4', '', 'native-live-shards must retain per-profile diagnostics '
                 'on failure and preserve safe full checkout')):
            changed = in_job(native, 'native-live-shards', before, after)
            self.assertNotEqual(changed, native)
            self.assertIn(finding, native_workflow_findings(changed))


class IndependentNativeProfiles(unittest.TestCase):
    def test_native_contract_rejects_lost_profiles_budgets_caches_and_diagnostics(self):
        native = (ROOT / '.github/workflows/native-live.yml').read_text()
        action = (ROOT / '.github/actions/setup-live-curl/action.yml').read_text()
        self.assertEqual(native_workflow_findings(native, action), [])
        mutations = [
            ('fail-fast: false', 'fail-fast: true'),
            ('    name: native-live (${{ matrix.profile }})',
             '    name: native-live (${{ matrix.profile }})\n    needs: prior'),
            ('needs: [authz, native-live, native-live-native]', 'needs: [authz]'),
            ('test "$PROFILES_RESULT" = success', 'true'),
            ('PROFILES_RESULT: ${{ needs.native-live.result }}', 'PROFILES_RESULT: success'),
            ('contents: read', 'contents: write'),
            ('persist-credentials: false', 'persist-credentials: true'),
            ('fetch-depth: 0', 'fetch-depth: 1'),
            ('PINEFORGE_REQUIRE_RELEASE_TAGS: "1"', 'PINEFORGE_REQUIRE_RELEASE_TAGS: "0"'),
            ('uses: ./.github/actions/setup-live-curl', 'uses: ./unpinned-curl'),
            ('ccache --zero-stats', 'ccache --show-stats'),
            ('    steps:\n', '    steps:\n'
             '      - uses: actions/cache/save@0057852bfaa89a56745cba8c7296529d2fc39830\n'),
            ('    steps:\n', '    steps:\n'
             '      - uses: actions/cache@0057852bfaa89a56745cba8c7296529d2fc39830\n'),
            ('name: ci-diagnostics-native-live-${{ matrix.profile }}',
             'name: ci-diagnostics-native-live'),
            ('--ccache ', '--ccache --test-timeout 900 '),
            ('--ccache ', '--ccache --ctest-timeout 1200 '),
            (NATIVE_EXCLUSION, NATIVE_EXCLUSION + ' --min-tests 1'),
            (NATIVE_EXCLUSION, NATIVE_EXCLUSION + ' || true'),
            ('--require-websocket', '--min-tests 1'),
            (NATIVE_EXCLUSION, "${{ inputs.exclude_slow && '--exclude-label slow' || '' }}"),
            ('id: verify\n', 'id: verify\n        if: success()\n'),
            ('id: verify\n', 'id: verify\n        timeout-minutes: 360\n'),
            ('      - name: Stage and summarize diagnostics\n        if: always()',
             '      - name: Stage and summarize diagnostics\n        if: success()'),
            ('      - name: Retain CI diagnostics\n        if: always()',
             '      - name: Retain CI diagnostics\n        if: success()'),
        ]
        for profile in ('native', 'live-sanitizers', 'live-tsan'):
            block = re.search(r'          - profile: ' + re.escape(profile)
                              + r'\n(?:            .*\n)+', native).group()
            mutations.append((block, ''))
            # A per-profile budget is not just refused when changed: with the
            # owner rule of 2026-10-12 (no time limit may fail a run for
            # slowness) its mere return must fail the contract, whatever its
            # value.
            for added in ('            job_minutes: 75\n', '            verify_minutes: 65\n',
                          '            test_timeout: 2700\n', '            ctest_timeout: 2820\n'):
                mutations.append((block, block + added))
        for before, after in mutations:
            with self.subTest(mutation=(before, after)):
                self.assertIn(before, native)
                self.assertTrue(native_workflow_findings(native.replace(before, after, 1), action))
        # Both entry points must keep the cold proof explicit and opt-in.
        for event in ('workflow_call', 'workflow_dispatch'):
            at = native.index('  ' + event + ':')
            cold = native.index('      cold_cache:', at)
            changed = native[:cold] + native[cold:].replace('default: false', 'default: true', 1)
            self.assertTrue(native_workflow_findings(changed, action))

    def test_curl_contract_rejects_cache_reentry_and_skipped_dependency_builds(self):
        native = (ROOT / '.github/workflows/native-live.yml').read_text()
        action = (ROOT / '.github/actions/setup-live-curl/action.yml').read_text()
        cases = [
            ('CURL_CACHE_HIT: "false"', 'CURL_CACHE_HIT: "true"',
             'pinned curl must always build the checksum-pinned dependency and publish curl-dir'),
            ('bash scripts/build_live_curl.sh --metadata', 'true',
             'pinned curl must always build the checksum-pinned dependency and publish curl-dir'),
            ('bash scripts/build_live_curl.sh build-native-deps 4', 'true',
             'pinned curl must always build the checksum-pinned dependency and publish curl-dir'),
            ('      id: curl-build\n', '      id: curl-build\n      if: success()\n',
             'pinned curl must always build the checksum-pinned dependency and publish curl-dir'),
            ('value: ${{ steps.dependencies.outputs.curl-dir }}', 'value: unpinned',
             'pinned curl must always build the checksum-pinned dependency and publish curl-dir'),
        ]
        for reference in ('actions/cache/restore', 'actions/cache/save', 'actions/cache'):
            cases.append(('  steps:\n', '  steps:\n'
                          f'    - uses: {reference}@0057852bfaa89a56745cba8c7296529d2fc39830\n',
                          'pinned curl must build cold without an Actions cache'))
        for before, after, finding in cases:
            with self.subTest(mutation=(before, after)):
                self.assertIn(before, action)
                self.assertIn(finding, native_workflow_findings(
                    native, action.replace(before, after, 1)))

    def test_native_aggregate_rejects_failure_cancellation_and_skip(self):
        native = (ROOT / '.github/workflows/native-live.yml').read_text()
        script = job_script(native, 'native-live-gate', 'Require every native profile to have passed')
        for authz, result, shards in ((authz, profile, shards)
                                      for authz in ('success', 'failure', 'cancelled', 'skipped', '')
                                      for profile in ('success', 'failure', 'cancelled', 'skipped', '')
                                      for shards in ('success', 'failure', 'cancelled', 'skipped', '')):
            with self.subTest(authz=authz, result=result, shards=shards):
                ran = subprocess.run(['bash', '-e', '-c', script], capture_output=True,
                                     env={**os.environ, 'AUTHZ_RESULT': authz, 'PROFILES_RESULT': result,
                                          'NATIVE_RESULT': shards})
                self.assertEqual(ran.returncode == 0, authz == result == shards == 'success', ran.stdout)
                if authz != 'success' or result != 'success' or shards != 'success':
                    self.assertEqual(ran.returncode, 1, ran.stdout)
                # A cancelled profile job is how the platform stops a hang at the job maximum: the
                # aggregate still fails, and the log names it as a HANG to re-run (EN-116).
                self.assertEqual(b'HANG (re-run)' in ran.stdout,
                                 'cancelled' in (result, shards), ran.stdout)

    def test_three_profiles_share_the_platform_maximum_and_no_fail_fast(self):
        native = (ROOT / '.github/workflows/native-live.yml').read_text()
        jobs = _jobs(native)
        for job_name, profiles in (('native-live', ('live-sanitizers', 'live-tsan')),
                                   ('native-live-shards', ('native',))):
            job = jobs[job_name]
            self.assertIn('fail-fast: false', job)
            for profile in profiles:
                self.assertIn(f'- profile: {profile}\n', job)
            # GitHub's platform maximum is the only bound on either matrix.
            self.assertNotRegex(job, r'(?m)^    timeout-minutes:')
            self.assertNotRegex(job, r'(?m)^        timeout-minutes:')
            for budget in ('matrix.job_minutes', 'matrix.verify_minutes',
                           '--test-timeout', '--ctest-timeout'):
                self.assertNotIn(budget, job)
        self.assertIn('needs: [authz, native-live, native-live-native]', jobs['native-live-gate'])

    def test_both_native_entry_points_and_dependencies_always_build_cold(self):
        native = (ROOT / '.github/workflows/native-live.yml').read_text()
        action = (ROOT / '.github/actions/setup-live-curl/action.yml').read_text()
        self.assertNotIn('actions/cache', native)
        self.assertNotIn('actions/cache', action)
        self.assertNotIn('steps.curl-cache', action)
        self.assertIn('CURL_CACHE_HIT: "false"', action)
        for job in ('native-live', 'native-live-shards'):
            setup = ci_preflight._step_named(ci_preflight._steps(_jobs(native)[job]),
                                             '        id: curl-deps')
            self.assertEqual(ci_preflight._step_values(setup, 'uses'),
                             ['./.github/actions/setup-live-curl'])
            self.assertEqual(ci_preflight._step_values(setup, 'if'), [])
            self.assertEqual(ci_preflight._step_block(setup, 'with'), [])


PREFLIGHT_SLICE_COUNT = 8


def slice_index(spec):
    if not re.fullmatch(r'[0-9]+/[0-9]+', spec):
        raise ValueError('slice must use I/8 with 1 <= I <= 8')
    index, count = map(int, spec.split('/'))
    if count != PREFLIGHT_SLICE_COUNT or not 1 <= index <= count:
        raise ValueError('slice must use I/8 with 1 <= I <= 8')
    return index - 1


def slice_test_ids(test_ids, spec):
    selected = sorted(test_ids)[slice_index(spec)::PREFLIGHT_SLICE_COUNT]
    if not selected:
        raise ValueError(f'slice {spec} selects no tests')
    return selected


class PreflightSliceLoader(unittest.TestLoader):
    """Keep whole test methods while slicing the loader's sorted full IDs."""

    def __init__(self, spec):
        super().__init__()
        slice_index(spec)
        self.spec = spec

    def loadTestsFromModule(self, module, *, pattern=None):
        pending = [super().loadTestsFromModule(module, pattern=pattern)]
        cases = {}
        while pending:
            item = pending.pop()
            if isinstance(item, unittest.TestSuite):
                pending.extend(item)
            else:
                test_id = item.id()
                if test_id in cases:
                    raise ValueError(f'duplicate unittest ID: {test_id}')
                cases[test_id] = item
        if self.errors:
            raise ValueError('cannot slice a failed unittest discovery')
        selected = slice_test_ids(cases, self.spec)
        return self.suiteClass(cases[test_id] for test_id in selected)


class ReaderRunTimeoutTests(unittest.TestCase):
    """The reader deadline is a parameter whose default is no deadline."""

    def test_default_is_no_deadline_and_the_variable_names_one(self):
        name = 'PINEFORGE_TEST_READER_TIMEOUT_SECONDS'
        self.assertIsNone(reader_run_timeout({}))
        self.assertIsNone(reader_run_timeout({name: ''}))
        self.assertIsNone(reader_run_timeout({name: '0'}))
        self.assertEqual(reader_run_timeout({name: '30'}), 30.0)
        self.assertEqual(reader_run_timeout({name: ' 2.5 '}), 2.5)
        with self.assertRaises(ValueError):
            reader_run_timeout({name: 'soon'})


class GkeCompareReaderTests(unittest.TestCase):
    """Execute both real compare steps; only the gh executable is a fixture."""

    READERS = {
        'admit': ('Read the payload-bound compare file list',
                  'compare response has no readable files list',
                  'PR changes 300+ files: admission by compare is truncated',
                  'compare response is missing a rename origin'),
        'result': ('Re-read the payload-bound compare list',
                   'second compare response is unreadable',
                   'second compare response is truncated at 300 files',
                   'second compare response is missing a rename origin'),
    }
    ENDPOINT = 'repos/pfrel/pineforge-engine/compare/' + 'b' * 40 + '...' + 'a' * 40
    MERGE_BASE, HEAD = 'c' * 40, 'a' * 40
    BASE_TREE, HEAD_TREE = (f'repos/pfrel/pineforge-engine/git/trees/{commit}?recursive=1'
                            for commit in ('c' * 40, 'a' * 40))

    def setUp(self):
        workflow = ROOT / '.github/workflows/gke-pr.yml'
        announce_compare_fixture_paths(workflow)
        self.workflow = workflow.read_text(encoding='utf-8')

    def reader(self, job):
        return job_script(self.workflow, job, self.READERS[job][0])

    @staticmethod
    def rows(count):
        return [{'filename': f'.github/workflows/check-{index}.yml', 'status': 'modified'}
                for index in range(count)]

    def run_reader(self, job, response, *, source=None, crash_transport=False, trees=None):
        # No inherited PATH: neither this reader nor its real classifier can
        # accidentally find the machine's gh executable or call the network.
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            script, gh = root / 'reader.py', root / 'gh'
            fixture, calls = root / 'fixture.json', root / 'calls.jsonl'
            paths, output = root / 'paths', root / 'github-output'
            announce_compare_fixture_paths(script, gh, fixture, calls, paths, output,
                                           root / 'python3', sys.executable,
                                           ROOT / 'scripts/ci_docs_only.py')
            script.write_text(self.reader(job) if source is None else source, encoding='utf-8')
            fixture.write_text(json.dumps({'endpoint': self.ENDPOINT, 'response': response,
                                           'trees': trees or {},
                                           'crash_transport': crash_transport}), encoding='utf-8')
            gh.write_text(f'#!{sys.executable} -I\n' + r'''
import json
from pathlib import Path
import re
import sys

root = Path(__file__).resolve().parent
fixture = json.loads((root / "fixture.json").read_text(encoding="utf-8"))
calls = root / "calls.jsonl"
requests = calls.read_text(encoding="utf-8").splitlines() if calls.exists() else []
if len(sys.argv) != 3 or sys.argv[1] != "api":
    raise SystemExit("unexpected fake gh arguments")
endpoint = sys.argv[2]
with calls.open("a", encoding="utf-8") as log:
    log.write(json.dumps(endpoint) + "\n")
if endpoint in fixture["trees"]:
    print(json.dumps(fixture["trees"][endpoint]))
    raise SystemExit(0)
if (endpoint != fixture["endpoint"]
        and not re.fullmatch(re.escape(fixture["endpoint"]) + r"\?per_page=100&page=[1-9]\d*",
                             endpoint)):
    raise SystemExit("compare fixture payload binding mismatch")
if fixture["crash_transport"]:
    raise SystemExit(23)  # Deliberate crash control; the reader must fail.
print(json.dumps(fixture["response"] if not requests else {"files": None}))
''', encoding='utf-8')
            gh.chmod(0o755)
            (root / 'python3').symlink_to(sys.executable)
            env = {'PATH': str(root), 'TMPDIR': str(root), 'PYTHONDONTWRITEBYTECODE': '1',
                   'REPO': 'pfrel/pineforge-engine', 'BASE_SHA': 'b' * 40, 'HEAD_SHA': 'a' * 40,
                   'PATH_FILE': str(paths), 'GITHUB_OUTPUT': str(output)}
            result = subprocess.run([sys.executable, '-I', str(script)], cwd=ROOT, env=env,
                                    capture_output=True, text=True, timeout=READER_RUN_TIMEOUT)
            requests = ([json.loads(line) for line in calls.read_text().splitlines()]
                        if calls.exists() else [])
            return (result, paths.read_bytes() if paths.exists() else None, requests,
                    output.read_text() if output.exists() else '')

    def assert_read(self, job, rows, *, source=None):
        result, data, requests, output = self.run_reader(job, {'files': rows}, source=source)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        expected = []
        for row in rows:
            expected.append(row['filename'])
            if 'previous_filename' in row:
                expected.append(row['previous_filename'])
        self.assertEqual(data, b'\0'.join(path.encode('utf-8') for path in expected) + b'\0')
        self.assertEqual(requests, [self.ENDPOINT])
        if job == 'result':
            values = dict(line.split('=', 1) for line in output.splitlines())
            self.assertEqual(values['github_only'], 'true')
            self.assertEqual(values['docs_only'], 'false')

    def assert_refused(self, job, response, message, *, source=None):
        result, data, requests, output = self.run_reader(job, response, source=source)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn(message, result.stderr)
        self.assertIsNone(data, 'a failed reader must not publish a path file')
        self.assertEqual(output, '', 'a failed reader must not publish classification')
        self.assertEqual(requests, [self.ENDPOINT])

    def test_205_files_are_read_once(self):
        for job in self.READERS:
            with self.subTest(job=job):
                self.assert_read(job, self.rows(205))

    def test_299_files_are_read_once(self):
        for job in self.READERS:
            with self.subTest(job=job):
                self.assert_read(job, self.rows(299))

    def test_50_file_control_is_read_once(self):
        for job in self.READERS:
            with self.subTest(job=job):
                self.assert_read(job, self.rows(50))

    def run_cut_list(self, job, listed, before, after, **changed_answers):
        """Read a change whose compare answer GitHub cut at 300 files.

        `before` and `after` map a path to its mode and object: the trees of the
        merge base and of the head. Each tree also lists a directory, whose own
        object moves with any file in it. `changed_answers` replaces keys of the
        tree answers.
        """
        def answer(commit, files):
            return {'truncated': False, 'tree': [
                {'path': 'docs', 'mode': '040000', 'type': 'tree', 'sha': commit},
                *({'path': path, 'mode': mode, 'sha': sha,
                   'type': 'commit' if mode == '160000' else 'blob'}
                  for path, (mode, sha) in files.items())]}

        trees = {self.BASE_TREE: answer(self.MERGE_BASE, before),
                 self.HEAD_TREE: answer(self.HEAD, after)}
        for endpoint, keys in changed_answers.items():
            trees[getattr(self, endpoint)].update(keys)
        self.assertGreaterEqual(len(listed), 300, 'the case must reach the cut list')
        rows = [{'filename': path, 'status': 'modified'} for path in listed[:300]]
        return self.run_reader(job, {'files': rows, 'merge_base_commit': {'sha': self.MERGE_BASE}},
                               trees=trees)

    def assert_cut_list_read(self, job, listed, before, after, expected, classes):
        import ci_docs_only
        result, data, requests, output = self.run_cut_list(job, listed, before, after)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        paths = data.decode('utf-8').removesuffix('\0').split('\0')
        self.assertEqual(paths, expected)
        self.assertEqual(requests, [self.ENDPOINT, self.BASE_TREE, self.HEAD_TREE])
        self.assertEqual(ci_docs_only.classify_paths(paths), classes)
        if job == 'result':
            names = ('docs_only', 'github_only', 'arm_relevant')
            self.assertEqual(output, ''.join(f'{name}={"true" if value else "false"}\n'
                                             for name, value in zip(names, classes)))

    @staticmethod
    def pages(count):
        """`count` changed documentation pages and one source file nobody touched."""
        pages = [f'docs/pages/page-{index:03}.md' for index in range(count)]
        source = {'src/engine.cpp': ('100644', '1' * 40)}
        return (pages, {**source, **{page: ('100644', '2' * 40) for page in pages}},
                {**source, **{page: ('100644', '3' * 40) for page in pages}})

    def test_300_or_more_documents_stay_documentation(self):
        for job in self.READERS:
            for count in (300, 448):
                with self.subTest(job=job, count=count):
                    pages, before, after = self.pages(count)
                    self.assert_cut_list_read(job, pages, before, after, pages,
                                              (True, False, False))

    def test_a_code_file_beyond_the_cut_list_makes_the_change_code(self):
        for job in self.READERS:
            for count in (300, 448):
                with self.subTest(job=job, count=count):
                    pages, before, after = self.pages(count)
                    after['src/engine.cpp'] = ('100644', '4' * 40)
                    self.assert_cut_list_read(job, pages, before, after,
                                              [*pages, 'src/engine.cpp'], (False, False, True))

    def test_every_kind_of_change_is_read_from_the_trees(self):
        pages, before, after = self.pages(300)
        before.update({'corpus': ('160000', '5' * 40), 'scripts/run.sh': ('100644', '6' * 40),
                       'tests/moved_from.cpp': ('100644', '7' * 40),
                       'tests/removed.cpp': ('100644', '8' * 40)})
        after.update({'corpus': ('160000', '9' * 40), 'scripts/run.sh': ('100755', '6' * 40),
                      'tests/added.cpp': ('100644', '0' * 40),
                      'tests/moved_to.cpp': ('100644', '7' * 40)})
        expected = ['corpus', *pages, 'scripts/run.sh', 'tests/added.cpp',
                    'tests/moved_from.cpp', 'tests/moved_to.cpp', 'tests/removed.cpp']
        for job in self.READERS:
            with self.subTest(job=job):
                self.assert_cut_list_read(job, pages, before, after, expected,
                                          (False, False, True))

    def test_a_truncated_tree_fails_closed(self):
        read = [self.ENDPOINT, self.BASE_TREE, self.HEAD_TREE]
        for job, (_, _, message, _) in self.READERS.items():
            for endpoint, count in (('BASE_TREE', 2), ('HEAD_TREE', 3)):
                for truncated in (True, None):
                    with self.subTest(job=job, tree=endpoint, truncated=truncated):
                        result, data, requests, output = self.run_cut_list(
                            job, *self.pages(448), **{endpoint: {'truncated': truncated}})
                        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
                        self.assertIn(message, result.stderr)
                        self.assertIsNone(data, 'a failed reader must not publish a path file')
                        self.assertEqual(output, '',
                                         'a failed reader must not publish classification')
                        self.assertEqual(requests, read[:count])

    def test_missing_null_and_non_list_files_fail_closed(self):
        for job, (_, message, _, _) in self.READERS.items():
            for response in ({}, {'files': None}, {'files': {}}, {'files': 'unreadable'}):
                with self.subTest(job=job, response=response):
                    self.assert_refused(job, response, message)

    def test_rename_without_origin_fails_closed(self):
        response = {'files': [{'filename': '.github/workflows/new.yml', 'status': 'renamed'}]}
        for job, (_, _, _, message) in self.READERS.items():
            with self.subTest(job=job):
                self.assert_refused(job, response, message)

    def test_299_renames_count_files_and_preserve_both_paths(self):
        rows = [dict(row, status='renamed',
                     previous_filename=f'.github/workflows/old-{index}.yml')
                for index, row in enumerate(self.rows(299))]
        for job in self.READERS:
            with self.subTest(job=job):
                self.assert_read(job, rows)

    def test_reader_validation_controls(self):
        for job in self.READERS:
            prefix = 'compare response' if job == 'admit' else 'second compare response'
            filename_message = ('compare response has an unreadable filename' if job == 'admit'
                                else 'second compare filename is unreadable')
            previous_message = ('compare response has an unreadable previous filename'
                                if job == 'admit' else 'second previous filename is unreadable')
            cases = [
                ([], f'{prefix} has no changed paths'),
                ([None], f'{prefix} has an unreadable file row'),
            ]
            for filename in (None, '', 'a/../b', 'a//b', 'a/./b', 'a\0b'):
                cases.append(([{'filename': filename}], filename_message))
                cases.append(([{'filename': '.github/workflows/new.yml', 'status': 'renamed',
                                'previous_filename': filename}], previous_message))
            for rows, message in cases:
                with self.subTest(job=job, rows=rows):
                    self.assert_refused(job, {'files': rows}, message)

    def test_reader_and_transport_crashes_propagate(self):
        for job in self.READERS:
            with self.subTest(job=job, crash='reader'):
                source = 'raise RuntimeError("deliberate compare reader crash")\n' + self.reader(job)
                result, data, requests, output = self.run_reader(
                    job, {'files': self.rows(50)}, source=source)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn('deliberate compare reader crash', result.stderr)
                self.assertIsNone(data)
                self.assertEqual(requests, [])
                self.assertEqual(output, '')
            with self.subTest(job=job, crash='transport'):
                result, data, requests, output = self.run_reader(
                    job, {'files': self.rows(50)}, crash_transport=True)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn('exit status 23', result.stderr)
                self.assertIsNone(data)
                self.assertEqual(requests, [self.ENDPOINT])
                self.assertEqual(output, '')

    def paged_reader(self, job, *, keep_cap=False):
        """Restore the old loop around the real reader's request and validation."""
        source = self.reader(job)
        if 'while True:\n' in source:
            return source  # The regression row also exercises the old main text.
        start = source.index('paths = []\n')
        body_start = start + len('paths = []\n')
        stop = source.index('if not paths:\n', body_start)
        body = source[body_start:stop]
        if not keep_cap:
            body, count = re.subn(
                r'(?m)^if len\(rows\) >= 300:\n(?:    [^\n]*\n)+', '', body)
            self.assertEqual(count, 1)
        endpoint = ('endpoint = f"repos/{repo}/compare/{base}...{head}?per_page=100&page={page}"'
                    if job == 'admit' else
                    'endpoint = (f"repos/{os.environ[\'REPO\']}/compare/"\n'
                    '            f"{os.environ[\'BASE_SHA\']}...{os.environ[\'HEAD_SHA\']}"\n'
                    '            f"?per_page=100&page={page}")')
        body, count = re.subn(r'(?ms)^endpoint = .*?\n(?=(?:result|response) = )',
                              lambda match: endpoint + '\n', body, count=1)
        self.assertEqual(count, 1)
        message = ('compare response is truncated at 3000 files' if job == 'admit'
                   else 'second compare response is truncated')
        body += (f'if len(paths) >= 3000:\n    raise SystemExit("{message}")\n'
                 'if len(rows) < 100:\n    break\npage += 1\n')
        return (source[:start] + 'page = 1\npaths = []\nwhile True:\n'
                + ''.join('    ' + line + '\n' for line in body.splitlines()) + source[stop:])

    def workflow_with_reader(self, job, source):
        before = '\n'.join('          ' + line if line else ''
                           for line in self.reader(job).splitlines())
        after = '\n'.join('          ' + line if line else '' for line in source.splitlines())
        return in_step(self.workflow, job, self.READERS[job][0], before, after)

    def test_restored_paging_loop_makes_205_file_success_assertion_red(self):
        for job, (_, message, _, _) in self.READERS.items():
            with self.subTest(job=job):
                source = self.paged_reader(job)
                result, data, requests, output = self.run_reader(
                    job, {'files': self.rows(205)}, source=source)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(message, result.stderr)
                self.assertEqual(requests, [self.ENDPOINT + f'?per_page=100&page={page}'
                                            for page in (1, 2)])
                self.assertIsNone(data)
                self.assertEqual(output, '')

    def test_exclusive_300_guard_makes_cap_refusal_assertion_red(self):
        for job in self.READERS:
            with self.subTest(job=job):
                source = self.reader(job)
                mutated = source.replace('if len(rows) >= 300:', 'if len(rows) > 300:', 1)
                self.assertNotEqual(mutated, source)
                # Demonstrate the wrong successful publication, not just a
                # missing error substring or a setup failure.
                self.assert_read(job, self.rows(300), source=mutated)

    def test_preflight_refuses_old_paging_loop(self):
        for job in self.READERS:
            for keep_cap in (False, True):
                with self.subTest(job=job, keep_cap=keep_cap):
                    changed = self.workflow_with_reader(job, self.paged_reader(job, keep_cap=keep_cap))
                    self.assertIn(
                        f'gke-pr.yml {job} must read the immutable compare list independently',
                        gke_admit_workflow_findings(changed))

    def test_preflight_pins_single_request_cap_and_messages(self):
        self.assertEqual(gke_admit_workflow_findings(self.workflow), [])
        for job, (_, unreadable, truncated, _) in self.READERS.items():
            source = self.reader(job)
            for before, after in (
                    ('if len(rows) >= 300:', 'if len(rows) > 300:'),
                    ('rows = response.get("files")', 'rows = response.get("files", [])'),
                    (unreadable, 'unreadable compare'),
                    (truncated, 'truncated compare'),
                    ('["gh", "api", endpoint]', '["gh", "api", "--paginate", endpoint]')):
                with self.subTest(job=job, mutation=after):
                    mutated = source.replace(before, after, 1)
                    self.assertNotEqual(mutated, source)
                    self.assertIn(
                        f'gke-pr.yml {job} must read the immutable compare list independently',
                        gke_admit_workflow_findings(self.workflow_with_reader(job, mutated)))

    def test_preflight_pins_the_tree_reader_and_still_admits_the_one_that_stops(self):
        for job, (_, _, truncated, _) in self.READERS.items():
            trees, stop = (form.replace('TRUNCATED', truncated) for form in (
                ci_preflight.GKE_COMPARE_TREES, ci_preflight.GKE_COMPARE_STOP))
            self.assertIn(trees, _jobs(self.workflow)[job], 'the shipped reader reads the trees')
            self.assertEqual(gke_admit_workflow_findings(
                in_job(self.workflow, job, trees, stop)), [])
            for before, after in (
                    ('response["merge_base_commit"]["sha"]', 'os.environ["BASE_SHA"]'),
                    ('is not False', 'is True'),
                    ('(entry["mode"], entry["sha"])', 'entry["sha"]'),
                    ('before.keys() | after.keys()', 'before.keys()'),
                    ('if before.get(path) != after.get(path)', 'if path in before')):
                with self.subTest(job=job, mutation=after):
                    self.assertIn(before, trees)
                    self.assertIn(
                        f'gke-pr.yml {job} must read the immutable compare list independently',
                        gke_admit_workflow_findings(in_job(
                            self.workflow, job, trees, trees.replace(before, after, 1))))


class GkePrArmProofTests(unittest.TestCase):
    """Exercise the workflow's arm decision and its actual result shell."""

    def setUp(self):
        workflow = ROOT / '.github/workflows/gke-pr.yml'
        announce_compare_fixture_paths(workflow)
        self.workflow = workflow.read_text(encoding='utf-8')

    def run_shell(self, script, values):
        return subprocess.run(
            ['bash', '--noprofile', '--norc', '-eo', 'pipefail', '-c', script],
            env={'PATH': os.environ.get('PATH', '/usr/bin:/bin'), **values},
            capture_output=True, text=True)

    def arm_result(self, relevant, outcome, *, legs_script=None, second=None,
                   native='success', docs_only='false', github_only='false'):
        # `native` reaches only the result step, so the legs step cannot be the
        # step that refuses it. A classified documentation class skips the proof
        # legs, and both classification reads agree on it.
        legs = job_script(self.workflow, 'legs', 'Require every proof leg')
        if legs_script is not None:
            legs = legs_script
        proof = self.run_shell(
            legs, {'BUILD_RESULT': 'success', 'DEBUG_RESULT': 'success',
                   'PARITY_RESULT': 'success', 'X86_RESULT': 'success',
                   'ARM_RELEVANT': relevant, 'ARM_RESULT': outcome})
        classified = 'true' in (docs_only, github_only)
        result = self.run_shell(
            job_script(self.workflow, 'result',
                       'Require an independently consistent successful result'),
            {'ADMIT_RESULT': 'success', 'ALLOWED': 'true', 'PREFLIGHT_RESULT': 'success',
             'X86_RESULT': native,
             'LEGS_RESULT': ('skipped' if classified
                             else 'success' if proof.returncode == 0 else 'failure'),
             'ADMIT_DOCS_ONLY': docs_only, 'ADMIT_GITHUB_ONLY': github_only,
             'SECOND_DOCS_ONLY': docs_only, 'SECOND_GITHUB_ONLY': github_only,
             'ADMIT_ARM_RELEVANT': relevant,
             'SECOND_ARM_RELEVANT': relevant if second is None else second,
             'CODE_EXTENSION': 'false'})
        return proof, result

    def test_arm_job_uses_admitted_head_and_the_debug_smoke_setup(self):
        jobs = _jobs(self.workflow)
        self.assertIn('build-arm', jobs)
        arm = jobs['build-arm']
        self.assertEqual(ci_preflight._needs(arm), ['admit'])
        self.assertEqual(ci_preflight._job_values(arm, 'runs-on', unquote=False),
                         [HOSTED_ARM])
        self.assertEqual(ci_preflight._job_values(arm, 'if'), [
            "${{ needs.admit.outputs.allowed == 'true' && "
            "needs.admit.outputs.docs_only != 'true' && "
            "needs.admit.outputs.github_only != 'true' && "
            "needs.admit.outputs.arm_relevant == 'true' }}"])
        self.assertNotRegex(arm, r'(?m)^\s*timeout-minutes:')
        steps = ci_preflight._steps(arm)
        # expectation corrected: 6 -> 5, because every CI round fits 15 minutes (owner,
        # 2026-11-13): arm64 runs build-debug's fast smoke, so the full Debug profile's
        # CTest pytest runner step is gone.
        self.assertEqual(len(steps), 5)
        machine = ci_preflight._step_named(steps, '      - name: Require the arm64 machine')
        self.assertTrue(machine)
        self.assertEqual(ci_preflight._step_values(machine, 'run'),
                         ['| test "$(uname -m)" = aarch64'])
        self.assertEqual(ci_preflight._step_values(machine, 'if'), [])
        # Every other step is build-debug's own, line for line: the admitted head, the
        # pinned Python, the smoke dependencies (no strace) and the fast Debug smoke.
        # A job's last step block also holds the blank lines that end the job, and
        # the smoke is the last step here but not in build-debug, whose collector
        # follows it, so the two blocks are compared without those blank lines.
        debug_steps = ci_preflight._steps(jobs['build-debug'])
        for name in ('Checkout the admitted head', 'Set up Python', 'Install dependencies',
                     'Verify Debug'):
            with self.subTest(step=name):
                actual = ci_preflight._step_named(steps, '      - name: ' + name)
                expected = ci_preflight._step_named(debug_steps, '      - name: ' + name)
                self.assertTrue(actual)
                self.assertEqual(actual.rstrip('\n'), expected.rstrip('\n'))
                self.assertEqual(ci_preflight._step_values(actual, 'if'), [])
        # The full Debug profile on arm64 runs outside GitHub CI now.
        self.assertNotIn('scripts/ci_verify.py', arm)
        self.assertNotIn('requirements-preflight.txt', arm)

    def test_arm_outputs_and_leg_bindings_are_independent_and_complete(self):
        jobs = _jobs(self.workflow)
        self.assertIn('      arm_relevant: ${{ steps.classify.outputs.arm_relevant }}',
                      jobs['admit'])
        self.assertEqual(ci_preflight._needs(jobs['legs']),
                         ['admit', 'build', 'build-debug', 'build-arm',
                          NATIVE_X86_JOB, 'corpus-parity-subset'])
        self.assertIn('ARM_RESULT: ${{ needs.build-arm.result }}', jobs['legs'])
        self.assertIn(f'X86_RESULT: ${{{{ needs.{NATIVE_X86_JOB}.result }}}}', jobs['legs'])
        self.assertIn('ARM_RELEVANT: ${{ needs.admit.outputs.arm_relevant }}', jobs['legs'])
        self.assertIn('ADMIT_ARM_RELEVANT: ${{ needs.admit.outputs.arm_relevant }}',
                      jobs['result'])
        self.assertIn('SECOND_ARM_RELEVANT: ${{ steps.second-classify.outputs.arm_relevant }}',
                      jobs['result'])
        self.assertIn('test "$SECOND_ARM_RELEVANT" = "$ADMIT_ARM_RELEVANT"',
                      jobs['result'])

    def test_arm_contract_refuses_smoke_shortcuts_and_skip_bypasses(self):
        self.assertIn('build-arm', _jobs(self.workflow))
        self.assertEqual(gke_admit_workflow_findings(self.workflow), [])
        # The variant tests cover the other setup and skip mutations. Keep the
        # smoke shortcuts against the checked-in workflow too: a smaller target, a
        # narrower label, a tolerated empty selection, and the full Debug profile in
        # place of the smoke (every CI round fits 15 minutes; it runs outside GitHub
        # CI). in_job anchors each mutation in build-arm: build-debug's Verify Debug
        # step is byte-identical and comes first in the file.
        verify = ci_preflight._step_named(ci_preflight._steps(_jobs(self.workflow)['build-arm']),
                                          '      - name: Verify Debug')
        smoke = verify.split('        run: |\n', 1)[1]
        self.assertIn('--target pineforge_pr_smoke', smoke)
        full_profile = ('          python3 scripts/ci_verify.py debug --build-dir build '
                        '--jobs "$(getconf _NPROCESSORS_ONLN)" --ccache\n')
        for before, after in (('--target pineforge_pr_smoke', '--target pineforge'),
                              ("-L '^fast$'", "-L '^fast$' -E '^test_ta$'"),
                              ('--no-tests=error', '--no-tests=ignore'),
                              (smoke, full_profile)):
            with self.subTest(after=after):
                changed = in_job(self.workflow, 'build-arm', before, after)
                self.assertNotEqual(changed, self.workflow)
                self.assertIn('gke-pr.yml build-arm must run the complete fast Debug smoke',
                              gke_admit_workflow_findings(changed))

    def test_arm_result_rejects_skipped_failed_or_cancelled_relevant_leg(self):
        for outcome in ('skipped', 'failure', 'cancelled', ''):
            with self.subTest(arm=outcome):
                proof, result = self.arm_result('true', outcome)
                self.assertNotEqual(proof.returncode, 0, proof.stdout + proof.stderr)
                self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_arm_decision_function_accepts_only_success_or_an_irrelevant_skip(self):
        script = job_script(self.workflow, 'legs', 'Require every proof leg')
        decision = re.search(r'(?ms)^arm_passed\(\) \{.*?^\}', script)
        self.assertIsNotNone(decision, 'the workflow must call its testable arm decision')
        self.assertIn('arm_passed "$ARM_RELEVANT" "$ARM_RESULT"', script)
        for relevant in ('true', 'false', '', 'unknown'):
            for outcome in ('success', 'skipped', 'failure', 'cancelled', ''):
                with self.subTest(relevant=relevant, arm=outcome):
                    ran = self.run_shell(
                        decision.group() + '\narm_passed "$ARM_RELEVANT" "$ARM_RESULT"\n',
                        {'ARM_RELEVANT': relevant, 'ARM_RESULT': outcome})
                    expected = (relevant in ('true', 'false') and
                                (outcome == 'success' or
                                 (relevant == 'false' and outcome == 'skipped')))
                    self.assertEqual(ran.returncode == 0, expected, ran.stdout + ran.stderr)
        for relevant, outcome in (('true', 'success'), ('false', 'skipped')):
            with self.subTest(relevant=relevant, arm=outcome):
                proof, result = self.arm_result(relevant, outcome)
                self.assertEqual(proof.returncode, 0, proof.stdout + proof.stderr)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_arm_result_rejects_second_read_disagreement_and_unanswered_flag(self):
        for admitted, second in (('true', 'false'), ('false', 'true'), ('', ''), ('unknown', 'unknown')):
            with self.subTest(admitted=admitted, second=second):
                _, result = self.arm_result(admitted, 'success', second=second)
                self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_native_x86_result_gates_every_coherent_class_with_its_named_refusal(self):
        step = 'Require an independently consistent successful result'
        refusal = '::error title=gke-pr result::native x86 GNU 13.3.0 build did not pass\n'
        docs_refusal = ('::error title=gke-pr result::native x86 GNU 13.3.0 build was not '
                        'skipped for a docs-only head\n')
        line = ('          test "$X86_RESULT" = success || '
                'fail "native x86 GNU 13.3.0 build did not pass"\n')
        # The docs-only shape: only a head admit classified docs-only skips the
        # build; every other class still needs its success, as before.
        docs_lines = ('          if test "$ADMIT_DOCS_ONLY" = true; then\n'
                      '            test "$X86_RESULT" = skipped || fail "native x86 GNU 13.3.0 '
                      'build was not skipped for a docs-only head"\n'
                      '          else\n'
                      '  ' + line +
                      '          fi\n')
        docs_skip = 'skipped for a docs-only head' in job_script(self.workflow, 'result', step)
        # Coherent metadata per class; only the native outcome varies.
        classes = (
            ('normal, arm relevant', 'true', 'success', {}),
            ('normal, arm irrelevant', 'false', 'skipped', {}),
            ('docs-only', 'false', 'skipped', {'docs_only': 'true'}),
            ('github-only', 'false', 'skipped', {'github_only': 'true'}),
        )
        for name, relevant, arm, klass in classes:
            skips = docs_skip and klass.get('docs_only') == 'true'
            passing = 'skipped' if skips else 'success'
            with self.subTest(klass=name, native=passing):
                _, result = self.arm_result(relevant, arm, native=passing, **klass)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            for native in ('success', 'failure', 'cancelled', 'skipped', ''):
                if native == passing:
                    continue
                with self.subTest(klass=name, native=native):
                    _, result = self.arm_result(relevant, arm, native=native, **klass)
                    # The one named refusal, with no setup failure beside it.
                    self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                    self.assertEqual(result.stdout, docs_refusal if skips else refusal)
                    self.assertEqual(result.stderr, '')
        # Control: the same step without its native decision ignores the input and
        # passes a failed native build, so the refusals above come from that decision.
        self.assertEqual(job_script(self.workflow, 'result', step).count(line.strip()), 1)
        self.workflow = in_step(self.workflow, 'result', step,
                                docs_lines if docs_skip else line, '')
        _, result = self.arm_result('true', 'success', native='failure')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_arm_aggregation_deliberate_crash_is_not_success(self):
        script = job_script(self.workflow, 'legs', 'Require every proof leg')
        self.assertIn('arm_passed "$ARM_RELEVANT" "$ARM_RESULT"', script)
        proof, result = self.arm_result('true', 'success', legs_script=script + '\nexit 23\n')
        self.assertEqual(proof.returncode, 23, proof.stdout + proof.stderr)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_arm_runner_allowlist_accepts_real_workflow_and_refuses_missing_reference(self):
        self.assertIn('build-arm', _jobs(self.workflow))
        mirror = ROOT / ci_preflight.RUNNER_ALLOWLIST_FILE
        announce_compare_fixture_paths(mirror)
        original = mirror.read_text()
        repository = ci_preflight.RUNNER_ALLOWLIST_REPOSITORY
        workflows = {'gke-pr.yml': self.workflow}
        self.assertFalse(any(not line.startswith('advisory:') for line in
                             ci_preflight.runner_allowlist_findings(
                                 workflows, original, repository)))
        reference = f'{repository}/.github/workflows/gke-pr.yml@refs/heads/main'
        # The hosted arm64 image needs no group-14 reference, so the real mirror is empty.
        self.assertNotIn(reference, original.splitlines())
        # The retired arm64 scale set on the same job needs the reference again, and the
        # exact reference admits it.
        retired = in_job(self.workflow, 'build-arm', runner_declaration(HOSTED_ARM),
                         runner_declaration(GKE_ARM))
        self.assertIn(
            f'gke-pr.yml: label "{GKE_ARM}" requires mirror line "{reference}"; '
            'the org runner group must contain it before merge',
            ci_preflight.runner_allowlist_findings({'gke-pr.yml': retired}, original, repository))
        listed = original.rstrip('\n') + '\n' + reference + '\n'
        self.assertFalse(any(not line.startswith('advisory:') for line in
                             ci_preflight.runner_allowlist_findings(
                                 {'gke-pr.yml': retired}, listed, repository)))
        unlisted = in_job(self.workflow, 'build-arm', runner_declaration(HOSTED_ARM),
                          runner_declaration('gke-unlisted-arm64'))
        self.assertIn(f'gke-pr.yml job build-arm must run on {HOSTED_ARM}',
                      ci_preflight.runner_findings({'gke-pr.yml': unlisted}))


class GkeArmAdmissionVariantTests(unittest.TestCase):
    """Run real rules over main and the complete, independently built #701 hunk."""

    WORKFLOW = ROOT / '.github/workflows/gke-pr.yml'
    # Job from #701 as it stands now. Its runner names the hosted arm64 image
    # instead of the retired 128 GB GKE arm64 scale set, and every CI round fits
    # 15 minutes (owner, 2026-11-13): its steps run build-debug's fast Debug smoke
    # instead of the full Debug profile (no CTest pytest runner, no strace).
    ARM_JOB = r'''  build-arm:
    needs: [admit]
    if: ${{ needs.admit.outputs.allowed == 'true' && needs.admit.outputs.docs_only != 'true' && needs.admit.outputs.github_only != 'true' && needs.admit.outputs.arm_relevant == 'true' }}
    runs-on: ubuntu-24.04-arm
    permissions: {contents: read}
    steps:
      - name: Require the arm64 machine
        run: |
          test "$(uname -m)" = aarch64
      - name: Checkout the admitted head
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
      # The arm64 smoke: the PR smoke target and the fast label, as build-debug
      # does on amd64. The full Debug profile on arm64 runs outside GitHub CI
      # (docs/ci.md, "Where the full suites run"); every CI round fits 15 minutes.
      - name: Verify Debug
        run: |
          cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug \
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
    # The same job before the 15-minute rule: the full Debug profile, its CTest pytest
    # runner and strace. gke_pr_legacy.yml (pinned by its hash) still carries it.
    LEGACY_ARM_JOB = r'''  build-arm:
    needs: [admit]
    if: ${{ needs.admit.outputs.allowed == 'true' && needs.admit.outputs.docs_only != 'true' && needs.admit.outputs.github_only != 'true' && needs.admit.outputs.arm_relevant == 'true' }}
    runs-on: ubuntu-24.04-arm
    permissions: {contents: read}
    steps:
      - name: Require the arm64 machine
        run: |
          test "$(uname -m)" = aarch64
      - name: Checkout the admitted head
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
      - name: Install the CTest pytest runner
        run: |
          python3 -m pip install --disable-pip-version-check --no-input \
            --require-hashes --only-binary ':all:' -r scripts/requirements-preflight.txt
      - name: Install dependencies (Linux)
        run: |
          sudo apt-get update
          sudo DEBIAN_FRONTEND=noninteractive apt-get install -y libeigen3-dev tzdata-legacy ccache strace
      - name: Verify Debug
        run: |
          python3 scripts/ci_verify.py debug --build-dir build --jobs "$(getconf _NPROCESSORS_ONLN)" --ccache

'''

    def setUp(self) -> None:
        announce_compare_fixture_paths(self.WORKFLOW)
        self.original = self.WORKFLOW.read_text(encoding='utf-8')
        actual_workflow = self.original
        actual_has_arm = 'build-arm' in _jobs(actual_workflow)
        if actual_has_arm:
            # Recover OLD from the reviewed hunk, then let the existing
            # independent construction below rebuild NEW and check the file.
            self.assertEqual(self.original.count(self.ARM_JOB), 1)
            self.original = self.original.replace(self.ARM_JOB, '', 1)
            self.original = in_job(
                self.original, 'legs',
                '    needs: [admit, build, build-debug, build-arm, build-x86-gcc133, corpus-parity-subset]\n',
                '    needs: [admit, build, build-debug, build-x86-gcc133, corpus-parity-subset]\n')
            for job, addition in (
                    ('admit', '      arm_relevant: ${{ steps.classify.outputs.arm_relevant }}\n'),
                    ('legs', '          ARM_RESULT: ${{ needs.build-arm.result }}\n'),
                    ('legs', '          ARM_RELEVANT: ${{ needs.admit.outputs.arm_relevant }}\n'),
                    ('legs', '          arm_passed() {\n'
                     '            case "$1:$2" in\n'
                     '              true:success|false:success|false:skipped) return 0 ;;\n'
                     '              *) return 1 ;;\n'
                     '            esac\n'
                     '          }\n'),
                    ('legs', '          arm_passed "$ARM_RELEVANT" "$ARM_RESULT"\n'),
                    ('result', '          ADMIT_ARM_RELEVANT: ${{ needs.admit.outputs.arm_relevant }}\n'),
                    ('result', '          SECOND_ARM_RELEVANT: ${{ steps.second-classify.outputs.arm_relevant }}\n'),
                    ('result', '          test "$SECOND_ARM_RELEVANT" = "$ADMIT_ARM_RELEVANT" || fail "arm relevance classification changed"\n'
                     '          case "$ADMIT_ARM_RELEVANT" in\n'
                     '            true|false) ;;\n'
                     '            *) fail "arm relevance classification is unanswered" ;;\n'
                     '          esac\n')):
                self.original = in_job(self.original, job, addition, '')
        self.assertNotIn('build-arm', _jobs(self.original))
        marker = '  corpus-parity-subset:\n'
        self.assertEqual(self.original.count(marker), 1)
        self.workflow = self.original.replace(marker, self.ARM_JOB + marker, 1)
        self.assertEqual(set(_jobs(self.workflow)), set(_jobs(self.original)) | {'build-arm'})
        self.assertEqual(self.workflow.replace(self.ARM_JOB, '', 1), self.original)
        # The remaining verbatim #701 workflow hunks; never use checker templates
        # to build this positive fixture.
        self.workflow = in_job(
            self.workflow, 'admit',
            '      github_only: ${{ steps.classify.outputs.github_only }}\n',
            '      github_only: ${{ steps.classify.outputs.github_only }}\n'
            '      arm_relevant: ${{ steps.classify.outputs.arm_relevant }}\n')
        self.workflow = in_job(
            self.workflow, 'legs',
            '    needs: [admit, build, build-debug, build-x86-gcc133, corpus-parity-subset]\n',
            '    needs: [admit, build, build-debug, build-arm, build-x86-gcc133, corpus-parity-subset]\n')
        self.workflow = in_step(
            self.workflow, 'legs', 'Require every proof leg',
            '          X86_RESULT: ${{ needs.build-x86-gcc133.result }}\n',
            '          ARM_RESULT: ${{ needs.build-arm.result }}\n'
            '          X86_RESULT: ${{ needs.build-x86-gcc133.result }}\n'
            '          ARM_RELEVANT: ${{ needs.admit.outputs.arm_relevant }}\n')
        self.workflow = in_step(
            self.workflow, 'legs', 'Require every proof leg',
            '          set -euo pipefail\n',
            '          set -euo pipefail\n'
            '          arm_passed() {\n'
            '            case "$1:$2" in\n'
            '              true:success|false:success|false:skipped) return 0 ;;\n'
            '              *) return 1 ;;\n'
            '            esac\n'
            '          }\n')
        self.workflow = in_step(
            self.workflow, 'legs', 'Require every proof leg',
            '          test "$DEBUG_RESULT" = success\n',
            '          test "$DEBUG_RESULT" = success\n'
            '          arm_passed "$ARM_RELEVANT" "$ARM_RESULT"\n')
        self.workflow = in_job(
            self.workflow, 'result',
            '          ADMIT_GITHUB_ONLY: ${{ needs.admit.outputs.github_only }}\n',
            '          ADMIT_GITHUB_ONLY: ${{ needs.admit.outputs.github_only }}\n'
            '          ADMIT_ARM_RELEVANT: ${{ needs.admit.outputs.arm_relevant }}\n')
        self.workflow = in_job(
            self.workflow, 'result',
            '          SECOND_GITHUB_ONLY: ${{ steps.second-classify.outputs.github_only }}\n',
            '          SECOND_GITHUB_ONLY: ${{ steps.second-classify.outputs.github_only }}\n'
            '          SECOND_ARM_RELEVANT: ${{ steps.second-classify.outputs.arm_relevant }}\n')
        self.workflow = in_step(
            self.workflow, 'result', 'Require an independently consistent successful result',
            '          test "$SECOND_GITHUB_ONLY" = "$ADMIT_GITHUB_ONLY" || fail "github-only classification changed"\n',
            '          test "$SECOND_GITHUB_ONLY" = "$ADMIT_GITHUB_ONLY" || fail "github-only classification changed"\n'
            '          test "$SECOND_ARM_RELEVANT" = "$ADMIT_ARM_RELEVANT" || fail "arm relevance classification changed"\n'
            '          case "$ADMIT_ARM_RELEVANT" in\n'
            '            true|false) ;;\n'
            '            *) fail "arm relevance classification is unanswered" ;;\n'
            '          esac\n')
        if actual_has_arm:
            self.assertEqual(self.workflow, actual_workflow)
        else:
            self.assertEqual(self.original, actual_workflow)

    def admission_findings(self, workflow: str, *, whole_tree: bool = False,
                           others: dict[str, str] | None = None) -> list[str]:
        with tempfile.TemporaryDirectory() as fetched:
            directory = Path(fetched)
            copies = ('.github/actionlint.yaml', '.github/actions/setup-live-curl/action.yml')
            workflows = {}
            if whole_tree:
                paths = sorted(path for path in (ROOT / '.github/workflows').iterdir()
                               if path.suffix in ('.yml', '.yaml'))
                announce_compare_fixture_paths(*paths)
                workflows = {path.name: path.read_text(encoding='utf-8') for path in paths}
            workflows.update({'gke-pr.yml': workflow, **(others or {})})
            targets = [directory / relative for relative in copies]
            targets += [directory / '.github/workflows' / name for name in workflows]
            announce_compare_fixture_paths(
                directory, *(ROOT / relative for relative in copies), *targets)
            for target in targets:
                target.parent.mkdir(parents=True, exist_ok=True)
            for relative in copies:
                shutil.copyfile(ROOT / relative, directory / relative)
            for name, text in workflows.items():
                (directory / '.github/workflows' / name).write_text(text, encoding='utf-8')
            return admit_rule_findings(directory, run_actionlint=False)

    def assert_arm_refused(self, changed: str, runner: list[str], *,
                           shape: tuple[str, ...] = (), baseline: str | None = None) -> None:
        original = self.workflow if baseline is None else baseline
        self.assertNotEqual(changed, original)
        self.assertEqual(gke_admit_workflow_findings(changed), list(shape))
        self.assertEqual(ci_preflight.runner_findings({'gke-pr.yml': changed}), runner)
        self.assertEqual(self.admission_findings(changed), [*shape, *runner])

    def test_complete_701_workflow_hunk_is_admitted(self) -> None:
        # Against 2cbf75ba this reports all seven actual admission findings.
        self.assertEqual(self.admission_findings(self.workflow), [])
        self.assertEqual(gke_admit_workflow_findings(self.workflow), [])
        self.assertEqual(ci_preflight.runner_findings({'gke-pr.yml': self.workflow}), [])

    def test_main_without_arm_job_is_still_admitted(self) -> None:
        self.assertEqual(gke_admit_workflow_findings(self.original), [])
        self.assertEqual(ci_preflight.runner_findings({'gke-pr.yml': self.original}), [])
        self.assertEqual(self.admission_findings(self.original), [])

    def test_native_x86_skips_only_a_docs_only_head_and_only_as_a_pair(self) -> None:
        """Today's x86 if and result step stay admitted, and so does the docs-only
        pair; half a pair, or a skip wider than a docs-only head, is refused."""
        x86, step = 'build-x86-gcc133', 'Require an independently consistent successful result'
        today_if = "    if: ${{ needs.admit.outputs.allowed == 'true' }}\n"
        docs_if = ("    if: ${{ needs.admit.outputs.allowed == 'true' && "
                   "needs.admit.outputs.docs_only != 'true' }}\n")
        today_line = ('          test "$X86_RESULT" = success || '
                      'fail "native x86 GNU 13.3.0 build did not pass"\n')
        docs_lines = ('          if test "$ADMIT_DOCS_ONLY" = true; then\n'
                      '            test "$X86_RESULT" = skipped || fail "native x86 GNU 13.3.0 '
                      'build was not skipped for a docs-only head"\n'
                      '          else\n'
                      '  ' + today_line +
                      '          fi\n')
        result_refusal = ('gke-pr.yml result must require admission, preflight, native x86 '
                          'and consistent proof results')
        x86_refusal = 'gke-pr.yml build-x86-gcc133 must follow admission and keep its path policy'
        wider_ifs = (
            # A github-only head would skip the build too.
            "    if: ${{ needs.admit.outputs.allowed == 'true' && "
            "needs.admit.outputs.docs_only != 'true' && "
            "needs.admit.outputs.github_only != 'true' }}\n",
            # A code head would skip the build.
            "    if: ${{ needs.admit.outputs.allowed == 'true' && "
            "needs.admit.outputs.arm_relevant != 'true' }}\n")
        loose_lines = docs_lines.replace(
            'if test "$ADMIT_DOCS_ONLY" = true; then',
            'if test "$ADMIT_DOCS_ONLY" = true || test "$ADMIT_GITHUB_ONLY" = true; then')
        for variant, live in (('OLD', self.original), ('NEW', self.workflow)):
            # Either live shape reduces to today's pair first.
            today = live
            if docs_if in _jobs(today)[x86]:
                today = in_job(today, x86, docs_if, today_if)
            if 'skipped for a docs-only head' in today:
                today = in_step(today, 'result', step, docs_lines, today_line)
            docs = in_step(in_job(today, x86, today_if, docs_if), 'result', step,
                           today_line, docs_lines)
            for shape, workflow in (('today', today), ('docs-only', docs)):
                with self.subTest(variant=variant, admitted=shape):
                    self.assertEqual(gke_admit_workflow_findings(workflow), [])
                    self.assertEqual(self.admission_findings(workflow), [])
            for shape, workflow, refusal in (
                    ('docs-only if with today\'s result', in_job(today, x86, today_if, docs_if),
                     result_refusal),
                    ('today\'s if with the docs-only result',
                     in_step(today, 'result', step, today_line, docs_lines), result_refusal),
                    ('github-only skip', in_job(docs, x86, docs_if, wider_ifs[0]), x86_refusal),
                    ('code-head skip', in_job(docs, x86, docs_if, wider_ifs[1]), x86_refusal),
                    ('skip accepted without docs_only',
                     in_step(docs, 'result', step, docs_lines, loose_lines), result_refusal)):
                with self.subTest(variant=variant, refused=shape):
                    self.assertIn(refusal, gke_admit_workflow_findings(workflow))
                    self.assertIn(refusal, self.admission_findings(workflow))

    def test_both_variants_pass_rules_over_all_real_workflows(self) -> None:
        # Include the real post call graph, reusable edges and per-label cap.
        for variant, workflow in (('OLD', self.original), ('NEW', self.workflow)):
            with self.subTest(variant=variant):
                self.assertEqual(self.admission_findings(workflow, whole_tree=True), [])

    def test_extra_unnamed_job_is_refused_in_each_variant(self) -> None:
        extra = ('\n  extra-proof:\n'
                 f'    runs-on: {HOSTED_X86}\n'
                 '    permissions: {contents: read}\n'
                 '    steps:\n      - run: "true"\n')
        for variant, original in (('OLD', self.original), ('NEW', self.workflow)):
            with self.subTest(variant=variant):
                self.assert_arm_refused(original + extra, [
                    'gke-pr.yml job extra-proof needs a pinned runner and time limit',
                ], shape=('gke-pr.yml must keep only its admitted PR jobs',), baseline=original)

    def test_arm_output_without_job_is_refused(self) -> None:
        changed = in_job(
            self.original, 'admit',
            '      github_only: ${{ steps.classify.outputs.github_only }}\n',
            '      github_only: ${{ steps.classify.outputs.github_only }}\n'
            '      arm_relevant: ${{ steps.classify.outputs.arm_relevant }}\n')
        self.assert_arm_refused(changed, [], baseline=self.original, shape=(
            'gke-pr.yml admit must publish only the base classifier outputs',))

    def test_arm_job_without_new_outputs_and_gates_is_refused(self) -> None:
        marker = '  corpus-parity-subset:\n'
        changed = self.original.replace(marker, self.ARM_JOB + marker, 1)
        self.assert_arm_refused(changed, [], baseline=self.original, shape=(
            'gke-pr.yml admit must publish only the base classifier outputs',
            'gke-pr.yml legs must require every selected proof',
            'gke-pr.yml result must require admission, preflight, native x86 and consistent proof results'))

    def test_arm_job_removed_without_reverting_new_gates_is_refused(self) -> None:
        changed = self.workflow.replace(self.ARM_JOB, '', 1)
        self.assert_arm_refused(changed, [], shape=(
            'gke-pr.yml admit must publish only the base classifier outputs',
            'gke-pr.yml legs must require every selected proof',
            'gke-pr.yml result must require admission, preflight, native x86 and consistent proof results'))

    def test_new_variant_requires_exact_classifier_outputs(self) -> None:
        for replacement in (
                '',
                '      arm_relevant: true\n',
                '      arm_relevant: ${{ steps.classify.outputs.arm_relevant }}\n'
                '      arm_extra: ${{ steps.classify.outputs.arm_extra }}\n'):
            with self.subTest(output=replacement):
                changed = in_job(
                    self.workflow, 'admit',
                    '      arm_relevant: ${{ steps.classify.outputs.arm_relevant }}\n',
                    replacement)
                self.assert_arm_refused(changed, [], shape=(
                    'gke-pr.yml admit must publish only the base classifier outputs',))

    def test_arm_job_without_legs_need_is_refused(self) -> None:
        changed = in_job(self.workflow, 'legs', 'build-debug, build-arm,', 'build-debug,')
        self.assert_arm_refused(changed, [], shape=(
            'gke-pr.yml legs must require every selected proof',))

    def test_arm_job_without_arm_passed_check_is_refused(self) -> None:
        changed = in_step(self.workflow, 'legs', 'Require every proof leg',
                          '          arm_passed "$ARM_RELEVANT" "$ARM_RESULT"\n', '')
        self.assert_arm_refused(changed, [], shape=(
            'gke-pr.yml legs must require every selected proof',))

    def test_old_result_with_new_legs_is_refused(self) -> None:
        marker = '      - name: Require an independently consistent successful result'
        old_step = ci_preflight._step_named(
            ci_preflight._steps(_jobs(self.original)['result']), marker)
        new_step = ci_preflight._step_named(
            ci_preflight._steps(_jobs(self.workflow)['result']), marker)
        self.assertTrue(old_step)
        self.assertTrue(new_step)
        changed = self.workflow.replace(new_step, old_step, 1)
        self.assert_arm_refused(changed, [], shape=(
            'gke-pr.yml result must require admission, preflight, native x86 and consistent proof results',))

    def test_old_legs_with_new_result_is_refused(self) -> None:
        old_body = _jobs(self.original)['legs']
        new_body = _jobs(self.workflow)['legs']
        changed = self.workflow.replace('  legs:' + new_body, '  legs:' + old_body, 1)
        self.assert_arm_refused(changed, [], shape=(
            'gke-pr.yml legs must require every selected proof',))

    def test_arm_steps_and_needs_cannot_be_extended(self) -> None:
        for before, after, finding in (
                ('    needs: [admit]\n', '    needs: [admit, preflight]\n',
                 'gke-pr.yml build-arm must follow admission and keep its path policy'),
                ('    steps:\n',
                 '    strategy:\n      matrix:\n        replica: [1]\n    steps:\n',
                 'gke-pr.yml build-arm must remain one fixed proof job'),
                ('    steps:\n', '    steps:\n      - name: Extra proof\n        run: "true"\n',
                 'gke-pr.yml build-arm must keep its arm64 smoke setup')):
            with self.subTest(change=after):
                changed = in_job(self.workflow, 'build-arm', before, after)
                self.assert_arm_refused(changed, [], shape=(finding,))

    def test_arm_verify_must_not_continue_on_error(self) -> None:
        # build-debug holds a byte-identical Verify Debug step and in_step changes the
        # first copy in the file, so anchor the mutation in build-arm's own job text.
        changed = in_job(self.workflow, 'build-arm',
                         '      - name: Verify Debug\n        run: |\n',
                         '      - name: Verify Debug\n        continue-on-error: true\n        run: |\n')
        self.assert_arm_refused(changed, [], shape=(
            'gke-pr.yml build-arm must not continue on error',))

    def test_arm_job_must_not_continue_on_error(self) -> None:
        changed = in_job(self.workflow, 'build-arm', '    steps:\n',
                         '    continue-on-error: true\n    steps:\n')
        self.assert_arm_refused(changed, [], shape=(
            'gke-pr.yml build-arm must not continue on error',))

    def test_arm_step_execution_overrides_are_refused(self) -> None:
        for declaration in (
                '        env:\n          CXX: clang++\n',
                '        shell: bash\n',
                '        working-directory: scripts\n'):
            with self.subTest(declaration=declaration):
                # build-arm's own Verify Debug: build-debug holds a byte-identical copy.
                changed = in_job(self.workflow, 'build-arm',
                                 '      - name: Verify Debug\n        run: |\n',
                                 '      - name: Verify Debug\n' + declaration + '        run: |\n')
                self.assert_arm_refused(changed, [], shape=(
                    'gke-pr.yml build-arm steps must not set env, shell or working-directory',))

    def test_quoted_arm_job_key_keeps_exact_existing_refusals(self) -> None:
        quoted = '  "build-arm":'
        self.assertEqual(self.workflow.count('  build-arm:\n'), 1)
        changed = self.workflow.replace('  build-arm:\n', quoted + '\n', 1)
        self.assertNotEqual(changed, self.workflow)
        self.assertNotIn('build-arm', _jobs(changed))
        # The plain-key job reader folds this job into build-debug and selects OLD.
        shape = [
            'gke-pr.yml job build-debug must keep its read-only permissions',
            f'gke-pr.yml job build-debug must use {HOSTED_X86}',
            'gke-pr.yml admit must publish only the base classifier outputs',
            'gke-pr.yml build-debug must follow admission and keep its path policy',
            'gke-pr.yml build-debug must run its complete fast Debug smoke',
            'gke-pr.yml build-debug must install only its smoke dependencies',
            'gke-pr.yml build-debug must retain exactly its four smoke steps '
            'and optional pinned final output collector',
            'gke-pr.yml legs must require every selected proof',
            'gke-pr.yml result must require admission, preflight, native x86 and consistent proof results',
            'gke-pr.yml build-debug must have one head checkout',
        ]
        # expectation corrected: three runner findings -> two (build-debug's parallelism
        # finding dropped), because the folded arm64 body runs build-debug's own fast
        # smoke now (every CI round fits 15 minutes) and has no ci_verify --jobs call left.
        runner = [
            'gke-pr.yml has jobs lines the runner contract cannot read',
            # Both runs-on lines of the folded body are now hosted labels, so the
            # GKE scalar and routing rules no longer fire; the exact pin still refuses.
            f'gke-pr.yml job build-debug must run on {HOSTED_X86}',
        ]
        number = changed.splitlines().index(quoted) + 1
        self.assertEqual(gke_admit_workflow_findings(changed), shape)
        self.assertEqual(ci_preflight.runner_findings({'gke-pr.yml': changed}), runner)
        self.assertEqual(self.admission_findings(changed), [
            f'.github/workflows/gke-pr.yml:{number}: unsupported YAML construct in a workflow '
            f'(quoted keys): rewrite it in plain block style; {quoted.strip()!r}',
            *shape, *runner,
        ])

    def test_arm_setup_and_gate_bypasses_are_refused(self) -> None:
        for job, before, after, finding in (
                ('build-arm', "arm_relevant == 'true'", "arm_relevant != 'true'",
                 'gke-pr.yml build-arm must follow admission and keep its path policy'),
                # Every CI round fits 15 minutes: arm64 runs build-debug's fast Debug
                # smoke, so a Release build, a re-added CTest pytest runner (the full
                # profile's step) and strace (its dependency) are each refused.
                ('build-arm', '-DCMAKE_BUILD_TYPE=Debug', '-DCMAKE_BUILD_TYPE=Release',
                 'gke-pr.yml build-arm must run the complete fast Debug smoke'),
                ('build-arm', 'test "$(uname -m)" = aarch64', 'test "$(uname -m)" = x86_64',
                 'gke-pr.yml build-arm must fail unless the machine is aarch64'),
                ('build-arm', '      - name: Install dependencies\n',
                 '      - name: Install the CTest pytest runner\n'
                 '        run: |\n'
                 '          python3 -m pip install --require-hashes -r scripts/requirements-preflight.txt\n'
                 '      - name: Install dependencies\n',
                 'gke-pr.yml build-arm must keep its arm64 smoke setup'),
                ('build-arm', 'tzdata-legacy ccache\n', 'tzdata-legacy ccache strace\n',
                 'gke-pr.yml build-arm must install only its smoke dependencies'),
                ('build-arm', "python-version: '3.12'", "python-version: '3.11'",
                 'gke-pr.yml build-arm must use the same pinned Python setup as build-debug'),
                ('build-arm', 'ref: ${{ needs.admit.outputs.head_sha }}', 'ref: ${{ github.sha }}',
                 'gke-pr.yml build-arm checkout must use the admitted immutable head'),
                ('legs', 'true:success|false:success|false:skipped',
                 'true:success|true:skipped|false:success|false:skipped',
                 'gke-pr.yml legs must require every selected proof'),
                ('result', 'steps.second-classify.outputs.arm_relevant',
                 'needs.admit.outputs.arm_relevant',
                 'gke-pr.yml result must require admission, preflight, native x86 and consistent proof results')):
            with self.subTest(job=job, change=after):
                changed = in_job(self.workflow, job, before, after)
                self.assert_arm_refused(changed, [], shape=(finding,))

    def test_existing_required_jobs_stay_required(self) -> None:
        for job, body in _jobs(self.original).items():
            with self.subTest(job=job):
                changed = self.original.replace(f'  {job}:' + body, '', 1)
                self.assertNotEqual(changed, self.original)
                self.assertIn(f'gke-pr.yml is missing job {job}',
                              ci_preflight.runner_findings({'gke-pr.yml': changed}))

    def test_unknown_second_arm_job_is_refused(self) -> None:
        extra = self.ARM_JOB.replace('  build-arm:\n', '  build-arm-extra:\n', 1)
        # The extra job is hosted arm64, which an unpinned job may use, so the contract
        # refuses it for having no pin rather than for its label.
        self.assert_arm_refused(self.workflow + extra, [
            'gke-pr.yml job build-arm-extra needs a pinned runner and time limit',
        ], shape=('gke-pr.yml must keep only its admitted PR jobs',))

    def test_wrong_architecture_or_arm_size_is_refused(self) -> None:
        # The arm64 job is pinned to the hosted arm64 image: the hosted x86 image, an older
        # arm64 release and the retired GKE scale sets are all refused at that pin. Only
        # the retired scale sets also trip the GKE routing rule.
        for label, retired in ((HOSTED_X86, False), ('ubuntu-22.04-arm', False),
                               ('gke-16cpu-32gb-amd64', True), ('gke-8cpu-16gb-arm64', True),
                               (GKE_ARM, True)):
            with self.subTest(label=label):
                changed = in_job(self.workflow, 'build-arm', runner_declaration(HOSTED_ARM),
                                 runner_declaration(label))
                runner = (['gke-pr.yml job build-arm may use GKE routing only at its exact '
                           'pinned job and label'] if retired else [])
                runner.append(f'gke-pr.yml job build-arm must run on {HOSTED_ARM}')
                self.assert_arm_refused(changed, runner,
                                        shape=(f'gke-pr.yml job build-arm must use {HOSTED_ARM}',))

    def test_job_container_and_services_are_refused(self) -> None:
        for declaration, finding in (
                ('    container: ubuntu:24.04\n',
                 'gke-pr.yml job build-arm must not declare a job container '
                 'on a pinned verification job'),
                ('    services:\n      redis:\n        image: redis:7\n',
                 'gke-pr.yml job build-arm must not declare job services '
                 'on a pinned verification job')):
            with self.subTest(declaration=declaration):
                changed = in_job(self.workflow, 'build-arm', '    steps:\n',
                                 declaration + '    steps:\n')
                self.assert_arm_refused(changed, [finding])

    def test_credential_permissions_are_refused(self) -> None:
        for permissions, credentials in (
                ('{contents: read, id-token: write}', True),
                ('{contents: read, id-token: read}', False),
                ('write-all', True)):
            with self.subTest(permissions=permissions):
                changed = in_job(self.workflow, 'build-arm',
                                 '    permissions: {contents: read}\n',
                                 f'    permissions: {permissions}\n')
                # Any id-token mention (even read) and every credential-bearing scope
                # is refused once on the pinned hosted job; the standard hosted image
                # carries no second, credential-class finding any more.
                runner = ['gke-pr.yml job build-arm must not expose credentials '
                          'on a pinned verification job']
                shape = []
                if 'id-token' in permissions:
                    shape.append('gke-pr.yml: secrets, id-token and environment are refused')
                shape.append('gke-pr.yml job build-arm must keep its read-only permissions')
                self.assert_arm_refused(changed, runner, shape=tuple(shape))

    def test_arm_secret_and_environment_are_refused(self) -> None:
        for declaration in (
                '    env:\n      ARM_TOKEN: ${{ secrets.ARM_TOKEN }}\n',
                '    environment: production\n'):
            with self.subTest(declaration=declaration):
                changed = in_job(self.workflow, 'build-arm', '    steps:\n',
                                 declaration + '    steps:\n')
                self.assert_arm_refused(changed, [
                    'gke-pr.yml job build-arm must not expose credentials on a pinned verification job',
                ], shape=('gke-pr.yml: secrets, id-token and environment are refused',))

    def test_absent_timeouts_are_required_and_added_timeouts_are_refused(self) -> None:
        arm = _jobs(self.workflow)['build-arm']
        self.assertEqual(ci_preflight._job_values(arm, 'timeout-minutes'), [])
        self.assertTrue(all(not ci_preflight._step_values(step, 'timeout-minutes')
                            for step in ci_preflight._steps(arm)))
        for minutes in (0, 1, 360):
            for level in ('job', 'step'):
                with self.subTest(minutes=minutes, level=level):
                    if level == 'job':
                        changed = in_job(self.workflow, 'build-arm', '    steps:\n',
                                         f'    timeout-minutes: {minutes}\n    steps:\n')
                    else:
                        # build-arm's own Verify Debug: build-debug holds a byte-identical copy.
                        changed = in_job(self.workflow, 'build-arm',
                                         '      - name: Verify Debug\n        run: |\n',
                                         '      - name: Verify Debug\n'
                                         f'        timeout-minutes: {minutes}\n        run: |\n')
                    self.assert_arm_refused(changed, [
                        'gke-pr.yml job build-arm must declare no timeout-minutes (owner #827)'])

    def test_arm_job_in_another_workflow_is_refused(self) -> None:
        # The admit job runs on the hosted x86 image, the required post-merge runner of an
        # unlisted workflow; only the hosted arm64 job is outside its exact pin.
        other = ('on: workflow_dispatch\npermissions: {}\njobs:\n  admit:\n'
                 f'    runs-on: {HOSTED_X86}\n'
                 '    permissions: {}\n    steps:\n      - run: true\n\n' + self.ARM_JOB)
        expected = [
            f'other-gke.yml job build-arm must run on {POST_RUNNER} for post-merge events',
        ]
        self.assertEqual(ci_preflight.runner_findings({'other-gke.yml': other}), expected)
        self.assertEqual(self.admission_findings(
            self.original, others={'other-gke.yml': other}), expected)

    def test_non_bare_scalar_runner_forms_are_refused(self) -> None:
        # Only the group mapping names a gke-* group, so only it also trips the GKE
        # scalar and routing rules; every other non-bare form fails the exact hosted pin.
        for runner, names_gke in ((f"'{HOSTED_ARM}'", False), (f'[{HOSTED_ARM}]', False),
                                  (f'["self-hosted","{HOSTED_ARM}"]', False),
                                  (f'{{group: gke-runners, labels: {HOSTED_ARM}}}', True),
                                  (f"${{{{ '{HOSTED_ARM}' }}}}", False)):
            with self.subTest(runner=runner):
                changed = in_job(self.workflow, 'build-arm', runner_declaration(HOSTED_ARM),
                                 runner_declaration(runner))
                findings = []
                if names_gke:
                    findings += ['gke-pr.yml job build-arm must use a bare scalar GKE scale-set name',
                                 'gke-pr.yml job build-arm may use GKE routing '
                                 'only at its exact pinned job and label']
                findings.append(f'gke-pr.yml job build-arm must run on {HOSTED_ARM}')
                # Expressions and group mappings have their own YAML whitelist
                # refusal; direct runner results isolate the scalar/pin contract.
                self.assertNotEqual(changed, self.workflow)
                self.assertEqual(ci_preflight.runner_findings({'gke-pr.yml': changed}), findings)
                self.assertEqual(gke_admit_workflow_findings(changed), [
                    f'gke-pr.yml job build-arm must use {HOSTED_ARM}'])
                if runner in (f"'{HOSTED_ARM}'", f'[{HOSTED_ARM}]',
                              f'["self-hosted","{HOSTED_ARM}"]'):
                    self.assertEqual(self.admission_findings(changed), [
                        f'gke-pr.yml job build-arm must use {HOSTED_ARM}', *findings])


class GkeAdmissionRuleTests(unittest.TestCase):
    """Red-first controls for the hosted admission and its fetched data rules."""

    WORKFLOW = ROOT / '.github/workflows/gke-pr.yml'

    def workflow(self) -> str:
        return self.WORKFLOW.read_text(encoding='utf-8')

    def assert_workflow_mutation(self, before: str, after: str, finding: str) -> None:
        self.assertNotEqual(before, after)
        self.assertIn(finding, gke_admit_workflow_findings(after))

    def test_real_admission_shape_is_accepted(self) -> None:
        self.assertEqual(gke_admit_workflow_findings(self.workflow()), [])

    def test_preflight_linter_prologue_is_used_once(self) -> None:
        original = self.workflow()
        finding = 'gke-pr.yml preflight must contain only checkout, linters and source checks'
        self.assertNotIn(finding, gke_admit_workflow_findings(original))
        for prologue in ('', '          set -euo pipefail\n' * 2):
            with self.subTest(prologue=prologue):
                changed = in_step(original, 'preflight', 'Install workflow linters',
                                  '          set -euo pipefail\n', prologue)
                self.assert_workflow_mutation(original, changed, finding)

    def test_proof_runner_forms_are_refused(self) -> None:
        original = self.workflow()
        for job, label in EXPECTED_GKE_JOBS['gke-pr.yml'].items():
            marker = re.search(
                r'(?m)^    runs-on:[^\n]*(?:\n      (?:group|labels):[^\n]*)*\n',
                _jobs(original)[job])
            self.assertIsNotNone(marker)
            runners = (
                f'group: gke-runners labels: {label}',
                f'{{group: gke-runners, labels: {label}}}',
                f'{{labels: {label}}}',
                f'[{label}]',
                f'["{label}"]',
                f'["self-hosted","{label}"]',
                f"${{{{ '{label}' }}}}",
                f"${{{{ inputs.runner || '{label}' }}}}",
                f"'{label}'",
                label.upper(),
                # Swap architectures so the arm job also receives a real mutation.
                HOSTED_ARM if label == HOSTED_X86 else HOSTED_X86,
                GKE_PR_16 if label != GKE_PR_16 else GKE_PR_32,
            )
            for runner in runners:
                with self.subTest(job=job, runner=runner):
                    changed = in_job(original, job, marker.group(), runner_declaration(runner))
                    self.assertIn(f'gke-pr.yml job {job} must use {label}',
                                  gke_admit_workflow_findings(changed))
                    self.assertIn(f'gke-pr.yml job {job} must run on {label}',
                                  ci_preflight.runner_findings({'gke-pr.yml': changed}))

    def test_trigger_mutation_is_red(self) -> None:
        original = self.workflow()
        changed = original.replace('pull_request_target:', 'pull_request:', 1)
        self.assert_workflow_mutation(original, changed,
                                      'gke-pr.yml: trigger must be exactly pull_request_target')

    def test_cache_secret_environment_and_local_workflow_mutations_are_red(self) -> None:
        original = self.workflow()
        mutations = (
            ('    permissions: {contents: read}\n',
             '    permissions: {contents: read}\n      environment: production\n',
             'gke-pr.yml: secrets, id-token and environment are refused'),
            ('      - name: Require an independently consistent successful result\n',
             '      - uses: actions/cache/save@0057852bfaa89a56745cba8c7296529d2fc39830 # v4.3.0\n'
             '      - name: Require an independently consistent successful result\n',
             'gke-pr.yml: admission legs must not use Actions cache'),
            ('\n  legs:\n',
             '      - uses: ./.github/workflows/ci.yml\n\n  legs:\n',
             'gke-pr.yml: reusable workflow calls are refused'),
        )
        for before, after, finding in mutations:
            with self.subTest(finding=finding):
                self.assert_workflow_mutation(original, original.replace(before, after, 1), finding)

    def test_result_and_checkout_mutations_are_red(self) -> None:
        original = self.workflow()
        with self.subTest(finding='gke-pr.yml result must run always'):
            self.assert_workflow_mutation(
                original,
                in_job(original, 'result', '    if: always()\n', '    if: success()\n'),
                'gke-pr.yml result must run always')
        cases = (
            ('    needs: [admit, preflight, build-x86-gcc133, legs]\n',
             '    needs: [admit, preflight]\n',
             'gke-pr.yml result must require admission, preflight, native x86 and consistent proof results'),
            ('          ref: ${{ needs.admit.outputs.head_sha }}\n',
             '          ref: ${{ github.event.pull_request.head.ref }}\n',
             'gke-pr.yml preflight checkout must use the admitted immutable head'),
            ('          ref: ${{ needs.admit.outputs.base_sha }}\n',
             '          ref: ${{ needs.admit.outputs.head_sha }}\n',
             'gke-pr.yml result checkout must use the base tree'),
            ('          ref: ${{ github.sha }}\n',
             '          ref: ${{ github.event.pull_request.head.sha }}\n',
             'gke-pr.yml admit checkout must use the base tree'),
        )
        for before, after, finding in cases:
            with self.subTest(finding=finding):
                self.assert_workflow_mutation(original, original.replace(before, after, 1), finding)

    def test_run_shell_interpolation_and_timeout_mutations_are_red(self) -> None:
        original = self.workflow()
        run_mutation = original.replace(
            '          set -euo pipefail\n',
            '          echo "${{ github.event.pull_request.head.ref }}"\n          set -euo pipefail\n',
            1)
        self.assert_workflow_mutation(original, run_mutation,
                                      'gke-pr.yml job admit must pass PR values through env')
        timeout_mutation = original.replace(
            '          set -euo pipefail\n',
            '          timeout 10 true\n          set -euo pipefail\n',
            1)
        self.assert_workflow_mutation(original, timeout_mutation,
                                      'gke-pr.yml admit must not declare a timeout or continue on error')

    def test_shape_bounds_are_real_independent_refusals(self) -> None:
        cases = (
            ('long-line.yml', 'x' * (ADMIT_MAX_LINE + 1) + '\n',
             f'long-line.yml:1: line length exceeds {ADMIT_MAX_LINE}'),
            ('many-lines.yml', ('x\n' * (ADMIT_MAX_LINES + 1)),
             f'many-lines.yml: line count exceeds {ADMIT_MAX_LINES}'),
            ('deep.yml', ('  ' * (ADMIT_MAX_DEPTH + 1)) + 'key: value\n',
             f'deep.yml:1: structure depth exceeds {ADMIT_MAX_DEPTH}'),
            ('large.yml', 'x' * (ADMIT_MAX_FILE_BYTES + 1),
             f'large.yml: fetched size exceeds {ADMIT_MAX_FILE_BYTES} bytes'),
        )
        for name, text, finding in cases:
            with self.subTest(name=name):
                self.assertIn(finding, admit_shape_findings({name: text}))
        total_findings = admit_shape_findings({
            f'file-{index}.yml': 'x' * (ADMIT_MAX_FILE_BYTES - 1)
            for index in range(5)})
        self.assertIn(f'admit: fetched total size exceeds {ADMIT_MAX_TOTAL_BYTES} bytes', total_findings)
        self.assertIn('admit: fetched file count 101 exceeds 100',
                      admit_shape_findings({f'count-{index}.yml': 'x\n' for index in range(101)}))
        self.assertIn('invalid.yml: fetched blob is not valid UTF-8',
                      admit_shape_findings({'invalid.yml': b'\xff'}))

    def test_parser_differential_rows_and_block_scalar_positive_control(self) -> None:
        positive = {
            'workflow.yml': (
                'permissions: {contents: read}\n'
                'runs-on: gke-2cpu-4gb-amd64\n'
                'run: |\n'
                '  echo "&& *.yml ${{ github.event_name }}"\n')
        }
        self.assertEqual(admit_yaml_findings(positive), [])
        negative = (
            'runs-on: [*alias]\n',
            'permissions: {<<: *x}\n',
            'uses: [x]\n',
            'runs-on: {group: gke-runners, labels: [x]}\n',
            'runs-on: ${{ fromJSON(matrix.runner) }}\n',
            'runs-on: [linux]\nruns-on: [windows]\n',
            '---\n',
            '? key\n',
            '"runs\\x2Don": linux\n',
            '\ufeffname: x\n',
            'run:\rvalue\n',
            'run: \x00\n',
            '  \tname: x\n',
        )
        for text in negative:
            with self.subTest(text=repr(text)):
                self.assertTrue(admit_yaml_findings({'negative.yml': text}))

    def test_bare_cr_in_scalar_values_is_refused(self) -> None:
        cases = (
            ('run:\rvalue\n', 1),
            ("name: 'before\rafter'\n", 1),
            ('name: "before\rafter"\n', 1),
            ('run: |\n  echo before\rafter\n', 2),
        )
        for text, line in cases:
            with self.subTest(text=repr(text)):
                self.assertIn(f'negative.yml:{line}: bare CR is not valid workflow YAML',
                              admit_yaml_findings({'negative.yml': text}))
        self.assertEqual(admit_yaml_findings({
            'positive.yml': 'name: "ordinary"\r\nrun: |\r\n  echo "ordinary"\r\n',
        }), [])

    def test_rules_only_reads_the_fetched_directory_as_data(self) -> None:
        with tempfile.TemporaryDirectory() as first, tempfile.TemporaryDirectory() as second, \
                tempfile.TemporaryDirectory() as fetched:
            directory = Path(fetched)
            for relative in ('.github/workflows/gke-pr.yml', '.github/actionlint.yaml',
                             '.github/actions/setup-live-curl/action.yml'):
                target = directory / relative
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(ROOT / relative, target)
            for relative in ('docs/ci.md', 'tests/CMakeLists.txt', 'scripts/ci_docs_only.py'):
                for tree, text in ((Path(first), (ROOT / relative).read_text()),
                                   (Path(second), 'contradictory source\n')):
                    target = tree / relative
                    target.parent.mkdir(parents=True, exist_ok=True)
                    target.write_text(text)
            with mock.patch.object(ci_preflight, 'ROOT', Path(first)):
                normal = admit_rule_findings(directory, run_actionlint=False)
            self.assertEqual(normal, [])
            with mock.patch.object(ci_preflight, 'ROOT', Path(second)):
                contradictory = admit_rule_findings(directory, run_actionlint=False)
            self.assertEqual(contradictory, normal)

    def test_admission_accepts_the_release_matrix_runner_under_its_fetched_path(self) -> None:
        # Admission names a fetched file by its repository path, so the one
        # `runs-on: ${{ matrix.runner }}` that release.yml carries must be
        # excused under `.github/workflows/release.yml`, not only as a bare name.
        release = hosted_matrix_release_workflow(
            (ROOT / '.github/workflows/release.yml').read_text())
        self.assertIn('runs-on: ${{ matrix.runner }}', release)
        refusal = 'every runs-on must be a literal value'
        with tempfile.TemporaryDirectory() as fetched:
            directory = Path(fetched)
            for relative in ('.github/workflows/gke-pr.yml', '.github/workflows/release.yml',
                             '.github/actionlint.yaml',
                             '.github/actions/setup-live-curl/action.yml'):
                target = directory / relative
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(ROOT / relative, target)
            (directory / '.github/workflows/release.yml').write_text(release)
            self.assertEqual(admit_rule_findings(directory, run_actionlint=False), [])
            # The excuse is for release.yml alone: the same line in another
            # workflow is still refused, under the same fetched-path naming.
            other = directory / '.github/workflows/other.yml'
            other.write_text('name: other\non: workflow_dispatch\njobs:\n  job:\n'
                             '    runs-on: ${{ matrix.runner }}\n    steps: []\n')
            findings = admit_rule_findings(directory, run_actionlint=False)
            self.assertTrue(any('other.yml' in finding and refusal in finding
                                for finding in findings), findings)

    def copy_repository_admission_inputs(self, directory: Path, *,
                                        without_admission: bool = False) -> None:
        ignore = shutil.ignore_patterns('gke-pr.yml') if without_admission else None
        shutil.copytree(ROOT / '.github/workflows', directory / '.github/workflows',
                        symlinks=True, ignore=ignore)
        shutil.copytree(ROOT / '.github/actions', directory / '.github/actions',
                        symlinks=True)
        shutil.copyfile(ROOT / '.github/actionlint.yaml', directory / '.github/actionlint.yaml',
                        follow_symlinks=False)

    def test_real_repository_admission_inputs_are_accepted(self) -> None:
        with tempfile.TemporaryDirectory() as fetched:
            directory = Path(fetched)
            self.copy_repository_admission_inputs(directory)
            # The hosted admit job runs actionlint; these unit rows check the text rules.
            self.assertEqual(admit_rule_findings(directory, run_actionlint=False), [])

    def test_reverting_release_runner_exemption_rejects_real_repository_inputs(self) -> None:
        with tempfile.TemporaryDirectory() as fetched:
            directory = Path(fetched)
            self.copy_repository_admission_inputs(directory)
            release_path = '.github/workflows/release.yml'
            release = hosted_matrix_release_workflow(
                (directory / release_path).read_text(encoding='utf-8'))
            (directory / release_path).write_text(release)
            runner = '    runs-on: ${{ matrix.runner }}'
            self.assertIn(runner, _jobs(release)['prebuilt'])
            lines = release.splitlines()
            self.assertEqual(lines.count(runner), 1)
            number = lines.index(runner) + 1

            source = inspect.getsource(ci_preflight._admit_flow_findings)
            guard = "Path(name).name == 'release.yml' and value == '${{ matrix.runner }}'"
            self.assertEqual(source.count(guard), 1)
            mutant = source.replace(
                guard, "name == 'release.yml' and value == '${{ matrix.runner }}'", 1)
            namespace = dict(admit_rule_findings.__globals__)
            exec(compile(mutant, '<release-runner-exemption-reverted>', 'exec'), namespace)
            # Rebind both real callers so the copied rule handles the fetched paths.
            for checker in (admit_yaml_findings, admit_rule_findings):
                exec(compile(inspect.getsource(checker),
                             '<admission-with-reverted-release-exemption>', 'exec'), namespace)
            findings = namespace['admit_rule_findings'](directory, run_actionlint=False)
            self.assertEqual(findings, [
                f'{release_path}:{number}: every runs-on must be a literal value'])
            with self.assertRaisesRegex(AssertionError, 'every runs-on must be a literal value'):
                self.assertEqual(findings, [])

    def test_real_repository_inputs_without_admission_workflow_are_refused(self) -> None:
        with tempfile.TemporaryDirectory() as fetched:
            directory = Path(fetched)
            self.copy_repository_admission_inputs(directory, without_admission=True)
            self.assertFalse((directory / '.github/workflows/gke-pr.yml').exists())
            self.assertEqual(admit_rule_findings(directory, run_actionlint=False), [
                'gke-pr.yml: admission workflow is missing'])


def main_admission_data_findings(workflows):
    """Exercise the ordinary data-only entry without executing a supplied checker."""
    copies = ('.github/actionlint.yaml', '.github/actions/setup-live-curl/action.yml')
    announce_compare_fixture_paths(*(ROOT / relative for relative in copies))
    with tempfile.TemporaryDirectory(prefix='admit-main-') as fetched:
        directory = Path(fetched)
        targets = [directory / relative for relative in copies]
        targets += [directory / '.github/workflows' / name for name in workflows]
        announce_compare_fixture_paths(directory, *targets)
        for target in targets:
            target.parent.mkdir(parents=True, exist_ok=True)
        for relative in copies:
            shutil.copyfile(ROOT / relative, directory / relative)
        for name, text in workflows.items():
            (directory / '.github/workflows' / name).write_text(text, encoding='utf-8')
        return admit_rule_findings(directory, run_actionlint=False)


def legacy_gke_arm_smoke(legacy):
    """gke_pr_legacy.yml as the admission contract takes it now.

    The pinned fixture still carries #701's full Debug profile arm64 job, which the
    contract refuses since every CI round fits 15 minutes (owner, 2026-11-13). Swap
    in the reviewed arm64 smoke job; the fixture bytes and their hash stay unchanged.
    """
    old = GkeArmAdmissionVariantTests.LEGACY_ARM_JOB
    if legacy.count(old) != 1:
        raise AssertionError('the legacy gke-pr.yml must hold the full-profile arm64 job once')
    return legacy.replace(old, GkeArmAdmissionVariantTests.ARM_JOB, 1)


class SplitHostedReleaseAdmission(unittest.TestCase):
    """The split layout must bind each architecture and its artifact handoff."""

    JOBS = ('release', 'prebuilt-x86', 'prebuilt-arm', 'upload', 'notify-hub')
    INVENTORY = ('release.yml split prebuilt must contain exactly release, prebuilt-x86, '
                 'prebuilt-arm, upload and notify-hub jobs')
    HEADER = 'release.yml {} must retain its reviewed header, permissions, dependencies and outputs'
    STEP = 'release.yml {} must retain step {} with its reviewed command and context'
    RAW = ('release.yml {} must retain the raw single-line all-library glibc checker '
           'invocation and its run context')
    CREDENTIAL = ('release.yml job {} must not receive the protected release '
                  'environment or release credentials')
    TRIGGER = ('release.yml split prebuilt must retain exactly its workflow_dispatch '
               'trigger and reviewed inputs')

    def setUp(self):
        fixture = ROOT / 'scripts/fixtures/ci_preflight/release_split_hosted_2167.yml'
        legacy = ROOT / 'scripts/fixtures/ci_preflight/release_legacy.yml'
        gke_fixture = ROOT / 'scripts/fixtures/ci_preflight/gke_pr_legacy.yml'
        release = ROOT / '.github/workflows/release.yml'
        announce_compare_fixture_paths(fixture, legacy, gke_fixture, release)
        split_bytes = fixture.read_bytes()
        self.assertEqual(hashlib.sha256(split_bytes).hexdigest(),
                         '0c782f0b663c83fcd0ea47646ba3f4f24a87d59b94cde51d95bb95407218b310')
        legacy_bytes = legacy.read_bytes()
        self.assertEqual(hashlib.sha256(legacy_bytes).hexdigest(),
                         '9572e9f99ef22b7d4aa21fcab2009deb812f00b682d65184c867b4d768e47eee')
        gke_bytes = gke_fixture.read_bytes()
        self.assertEqual(hashlib.sha256(gke_bytes).hexdigest(),
                         '21025075090a0a40bfd7360e54a36a0c9bbac9bb8109fbbaa86edce347c27b87')
        self.split = split_bytes.decode('utf-8')
        self.legacy = legacy_bytes.decode('utf-8')
        self.shipped = release.read_text(encoding='utf-8')
        self.gke = legacy_gke_arm_smoke(gke_bytes.decode('utf-8'))

    def step(self, job, name):
        step = ci_preflight._step_named(ci_preflight._steps(_jobs(self.split)[job]),
                                        '      - name: ' + name)
        self.assertTrue(step, (job, name))
        return step

    def mutate_step(self, job, name, before, after):
        step = self.step(job, name)
        self.assertIn(before, step)
        changed = in_job(self.split, job, step, step.replace(before, after, 1))
        self.assertNotEqual(changed, self.split)
        return changed

    def assert_refused(self, changed, finding):
        self.assertNotEqual(changed, self.split)
        self.assertIn(finding, ci_preflight.release_prebuilt_workflow_findings(changed))
        self.assertIn(finding, ci_preflight.runner_findings({'release.yml': changed}))
        self.assertIn(finding, main_admission_data_findings(
            {'gke-pr.yml': self.gke, 'release.yml': changed}))

    def test_only_the_typed_eigen_dir_flag_is_admitted_in_both_layouts(self):
        # The untyped flag leaves Eigen3_DIR UNINITIALIZED in the cache, so the
        # reviewed grep for Eigen3_DIR:PATH fails: only the typed flag is admitted.
        untyped = ci_preflight.EIGEN_DIR_UNTYPED
        typed = ci_preflight.EIGEN_DIR_TYPED
        for workflow in (self.split, self.legacy):
            with self.subTest(jobs=tuple(_jobs(workflow))):
                self.assertIn(typed, workflow)
                self.assertEqual(ci_preflight.release_prebuilt_workflow_findings(workflow), [])
                self.assertEqual(ci_preflight.runner_findings({'release.yml': workflow}), [])
                self.assertEqual(main_admission_data_findings(
                    {'gke-pr.yml': self.gke, 'release.yml': workflow}), [])
                reverted = workflow.replace(typed, untyped)
                self.assertNotEqual(reverted, workflow)
                self.assertTrue(ci_preflight.release_prebuilt_workflow_findings(reverted))
                self.assertTrue(ci_preflight.runner_findings({'release.yml': reverted}))
                self.assertTrue(main_admission_data_findings(
                    {'gke-pr.yml': self.gke, 'release.yml': reverted}))
        moved = self.split.replace(typed, '-DEigen3_DIR:PATH=/outside')
        self.assertTrue(ci_preflight.release_prebuilt_workflow_findings(moved))

    def test_legacy_and_split_layouts_dispatch_through_real_parsers(self):
        # Exercise the matrix forms and the intended split through the same
        # checker entry points, independently of later workflow cutovers.
        for workflow in (self.shipped, self.legacy,
                         legacy_release_workflow(self.legacy), self.split):
            with self.subTest(jobs=tuple(_jobs(workflow))):
                self.assertEqual(ci_preflight.release_credential_findings(workflow), [])
                self.assertEqual(ci_preflight.release_prebuilt_workflow_findings(workflow), [])
                self.assertEqual(ci_preflight.runner_findings({'release.yml': workflow}), [])
                self.assertEqual(main_admission_data_findings(
                    {'gke-pr.yml': self.gke, 'release.yml': workflow}), [])
        paths = [ROOT / path for path in CI_SOURCES]
        probe = ROOT / '.github/workflows/release-ruleset-probe.yml'
        diagnostic = ROOT / '.github/workflows/prebuilt-hosted-diagnostic.yml'
        announce_compare_fixture_paths(*paths, probe, diagnostic)
        self.assertEqual(ci_workflow_findings(
            *(path.read_text(encoding='utf-8') for path in paths),
            others={'release.yml': self.split, 'gke-pr.yml': self.gke,
                    'prebuilt-hosted-diagnostic.yml': diagnostic.read_text(encoding='utf-8'),
                    'release-ruleset-probe.yml': probe.read_text(encoding='utf-8')}), [])

    def test_each_split_step_is_required_and_cannot_be_weakened(self):
        self.assertEqual(
            {job: len(ci_preflight._steps(_jobs(self.split)[job])) for job in self.JOBS},
            {'release': 12, 'prebuilt-x86': 15, 'prebuilt-arm': 14, 'upload': 4, 'notify-hub': 2})
        for job in self.JOBS:
            for step in ci_preflight._steps(_jobs(self.split)[job]):
                name, = ci_preflight._step_values(step, 'name')
                for replacement in ('', step.replace('\n', '\n        continue-on-error: true\n', 1)):
                    with self.subTest(job=job, step=name, removed=not replacement):
                        changed = in_job(self.split, job, step, replacement)
                        self.assert_refused(changed, self.STEP.format(job, name))

    def test_split_inventory_refuses_partial_hybrid_unknown_and_duplicate_jobs(self):
        for job in self.JOBS:
            body = _jobs(self.split)[job]
            with self.subTest(missing=job):
                self.assert_refused(self.split.replace(f'  {job}:' + body, '', 1),
                                    self.INVENTORY)
        legacy = _jobs(self.legacy)['prebuilt']
        for addition in ('\n  prebuilt:' + legacy,
                         '\n  surprise:\n    runs-on: ubuntu-24.04\n'
                         '    steps:\n      - run: true\n',
                         '\n  upload:' + _jobs(self.split)['upload']):
            with self.subTest(addition=addition.splitlines()[1]):
                self.assert_refused(self.split + addition, self.INVENTORY)

    def test_legacy_inventory_rejects_missing_extra_and_duplicate_jobs(self):
        finding = 'release.yml prebuilt must retain exactly release, prebuilt and notify-hub jobs'
        self.assertEqual(set(_jobs(self.legacy)), {'release', 'prebuilt', 'notify-hub'})
        mutations = [(f'  {job}:' + body, '')
                     for job, body in _jobs(self.legacy).items()]
        mutations += [
            ('\n  prebuilt:', '\n  unexpected:\n    runs-on: ubuntu-24.04\n'
             '    steps:\n      - run: true\n\n  prebuilt:'),
            ('\n  prebuilt:', '\n  prebuilt:\n    runs-on: ubuntu-24.04\n'
             '    steps:\n      - run: true\n\n  prebuilt:'),
        ]
        for before, after in mutations:
            with self.subTest(before=before.splitlines()[0], after=after):
                self.assertIn(before, self.legacy)
                changed = self.legacy.replace(before, after, 1)
                self.assertNotEqual(changed, self.legacy)
                self.assert_refused(changed, finding)

    def test_split_dispatch_trigger_and_all_input_shapes_are_pinned(self):
        for before, after in (
                ('on:\n  workflow_dispatch:\n', 'on:\n  push:\n'),
                ('on:\n  workflow_dispatch:\n', 'on:\n  pull_request:\n'),
                ('on:\n  workflow_dispatch:\n', 'on:\n  workflow_call:\n'),
                ('on:\n  workflow_dispatch:\n',
                 'on:\n  push:\n  workflow_dispatch:\n'),
                ('on:\n  workflow_dispatch:\n',
                 'on:\n  workflow_dispatch:\n  workflow_dispatch:\n'),
                ('on:\n  workflow_dispatch:\n',
                 'on:\n  workflow_dispatch:\non:\n  workflow_dispatch:\n'),
                ('    inputs:\n', ''),
                ('    inputs:\n', '    inputs: {}\n'),
                ('      bump:\n', '      increment:\n'),
                ('        type: choice\n', '        type: string\n'),
                ('        required: true\n', '        required: false\n'),
                ('        default: patch\n', '        default: major\n'),
                ('          - major\n', '          - major\n          - arbitrary\n'),
                ('      override:\n', '      override_disabled:\n'),
                ("        default: ''\n", "        default: '1.0.0'\n"),
                ('        type: string\n', '        type: boolean\n'),
                ('      dry_run:\n', '      dry_run_disabled:\n'),
                ('        type: boolean\n', '        type: string\n'),
                ('        default: false\n', '        default: true\n'),
                ('    inputs:\n', '    inputs:\n      token:\n        type: string\n')):
            with self.subTest(before=before, after=after):
                self.assertIn(before, self.split)
                changed = self.split.replace(before, after, 1)
                self.assert_refused(changed, self.TRIGGER)
                self.assertIn(self.CREDENTIAL.format('prebuilt-x86'),
                              ci_preflight.release_credential_findings(changed))

    def test_release_and_notify_action_and_dispatch_pins_are_binding(self):
        for job, name, before, after in (
                ('release', 'Mint org App token',
                 'd72941d797fd3113feb6b93fd0dec494b13a2547', '0' * 40),
                ('release', 'Refuse unless pineforge/verify and pineforge/parity are green',
                 'python3 scripts/ci_release_gate.py gate', 'true # gate disabled'),
                ('notify-hub', 'Mint org App token (hub dispatch)',
                 'd72941d797fd3113feb6b93fd0dec494b13a2547', '0' * 40),
                ('notify-hub', 'Mint org App token (hub dispatch)',
                 'repositories: pineforge-release', 'repositories: pineforge-engine'),
                ('notify-hub', 'Dispatch engine-release -> pineforge-release',
                 'gh api repos/pineforge-4pass/pineforge-release/dispatches',
                 'gh api repos/pineforge-4pass/other/dispatches'),
                ('notify-hub', 'Dispatch engine-release -> pineforge-release',
                 '-f event_type=engine-release', '-f event_type=other'),
                ('notify-hub', 'Dispatch engine-release -> pineforge-release',
                 '-F "client_payload[prerelease]=${PRERELEASE}"',
                 '-f "client_payload[prerelease]=${PRERELEASE}"')):
            with self.subTest(job=job, step=name, before=before):
                self.assert_refused(self.mutate_step(job, name, before, after),
                                    self.STEP.format(job, name))

    def test_x86_credential_exception_requires_the_exact_reader(self):
        announce_compare_fixture_paths(ROOT / 'scripts/ci_preflight.py')
        source = inspect.getsource(ci_preflight.release_credential_findings)
        guard = 'and _release_split_toolchain_reader_is_pinned(workflow, body)'
        self.assertIn(guard, source)
        self.assertEqual(source.count(guard), 1)
        mutant = source.replace(guard, 'and True', 1)
        self.assertNotEqual(mutant, source)
        namespace = dict(ci_preflight.release_credential_findings.__globals__)
        exec(compile(mutant, '<release-reader-exemption-without-pin>', 'exec'), namespace)
        unchecked = namespace['release_credential_findings']
        self.assertEqual(ci_preflight.release_credential_findings(self.split), [])
        self.assertEqual(unchecked(self.split), [])
        for before, after in (
                ('create_credentials_file: false', 'create_credentials_file: true'),
                ('export_environment_variables: false', 'export_environment_variables: true'),
                ('    steps:\n', '    environment: release\n    steps:\n')):
            with self.subTest(before=before):
                if before == '    steps:\n':
                    self.assertIn(before, _jobs(self.split)['prebuilt-x86'])
                    changed = in_job(self.split, 'prebuilt-x86', before, after)
                else:
                    changed = self.mutate_step(
                        'prebuilt-x86', 'Authenticate the dedicated toolchain reader', before, after)
                self.assertNotEqual(changed, self.split)
                finding = self.CREDENTIAL.format('prebuilt-x86')
                self.assertIn(finding, ci_preflight.release_credential_findings(changed))
                self.assertIn(finding, ci_preflight.runner_findings({'release.yml': changed}))
                self.assertIn(finding, main_admission_data_findings(
                    {'gke-pr.yml': self.gke, 'release.yml': changed}))
                self.assertNotIn(finding, unchecked(changed))

    def test_runner_strict_scan_covers_arm_and_upload_raw_secret_expressions(self):
        announce_compare_fixture_paths(ROOT / 'scripts/ci_preflight.py')
        source = inspect.getsource(ci_preflight.runner_findings)
        guard = "'prebuilt', 'prebuilt-x86', 'prebuilt-arm', 'upload'"
        self.assertIn(guard, source)
        self.assertEqual(source.count(guard), 1)
        mutant = source.replace(guard, "'prebuilt', 'prebuilt-x86'", 1)
        self.assertNotEqual(mutant, source)
        namespace = dict(ci_preflight.runner_findings.__globals__)
        exec(compile(mutant, '<release-runner-without-arm-upload-strict-scan>', 'exec'), namespace)
        unchecked = namespace['runner_findings']
        for job, step in (('prebuilt-arm', 'Configure'),
                          ('upload', 'Verify both tarballs against build outputs')):
            with self.subTest(job=job):
                # GitHub evaluates expressions even in shell comments. Move
                # the job off hosted so the independent routing guard must act.
                changed = self.mutate_step(
                    job, step, '          set -euo pipefail\n',
                    '          set -euo pipefail\n          # ${{ secrets.DEPLOY_TOKEN }}\n')
                runner, = ci_preflight._job_values(_jobs(changed)[job], 'runs-on')
                self.assertIn('runs-on: ' + runner, _jobs(changed)[job])
                changed = in_job(changed, job, 'runs-on: ' + runner, 'runs-on: self-hosted')
                self.assertNotEqual(changed, self.split)
                finding = (f'release.yml job {job} must keep production credentials '
                           'on a hosted standard runner')
                self.assertIn(finding, ci_preflight.runner_findings({'release.yml': changed}))
                mutant_findings = unchecked({'release.yml': changed})
                self.assertNotIn(finding, mutant_findings)
                self.assertIn(self.CREDENTIAL.format(job), mutant_findings)

    def test_x86_oidc_caller_guards_admit_only_main_dispatch_from_this_workflow(self):
        job = 'prebuilt-x86'
        for before, after in (
                ("github.ref == 'refs/heads/main'",
                 "(github.ref == 'refs/heads/main' || startsWith(github.ref, 'refs/tags/v'))"),
                ("github.event_name == 'workflow_dispatch'",
                 "github.event_name == 'push'"),
                ("github.ref == 'refs/heads/main'", "github.ref == 'refs/heads/other'"),
                ('pineforge-engine/.github/workflows/release.yml@{0}',
                 'pineforge-engine/.github/workflows/other.yml@{0}')):
            with self.subTest(header=before, after=after):
                self.assertIn(before, _jobs(self.split)[job])
                changed = in_job(self.split, job, before, after)
                self.assert_refused(changed, self.HEADER.format(job))
                self.assertIn(self.CREDENTIAL.format(job),
                              ci_preflight.release_credential_findings(changed))
        name = 'Refuse an untrusted toolchain caller'
        for before, after in (
                ('case "${REF}" in refs/heads/main)',
                 'case "${REF}" in refs/heads/main|refs/tags/v*)'),
                ('[[ "${EVENT}" == workflow_dispatch ]]', '[[ "${EVENT}" == push ]]'),
                ('case "${REF}" in refs/heads/main)', 'case "${REF}" in refs/heads/other)'),
                ('pineforge-engine/.github/workflows/release.yml@${REF}',
                 'pineforge-engine/.github/workflows/other.yml@${REF}')):
            with self.subTest(caller=before, after=after):
                changed = self.mutate_step(job, name, before, after)
                self.assert_refused(changed, self.STEP.format(job, name))
                self.assertIn(self.CREDENTIAL.format(job),
                              ci_preflight.release_credential_findings(changed))

    def test_both_raw_glibc_invocations_bind_arguments_context_streams_and_exit(self):
        name = "Check every staged library's glibc floor"
        command = ('          if python3 scripts/check_prebuilt_glibc.py "${STAGE_DIR}" '
                   '--baseline-root "${BASELINE_DIR}" '
                   '> "${log}/stdout.jsonl" 2> "${log}/stderr.txt"; then')
        mutations = [
            (command, ''),
            (command, '          # ' + command.lstrip()),
            ('"${STAGE_DIR}" --baseline-root', '"${STAGE_DIR}/lib/libpineforge.a" --baseline-root'),
            ('--baseline-root "${BASELINE_DIR}"', ''),
            ('--baseline-root "${BASELINE_DIR}"', '--baseline-root "${STAGE_DIR}"'),
            (' > "${log}/stdout.jsonl"', ' > /dev/null'),
            (' 2> "${log}/stderr.txt"', ' 2> /dev/null'),
            ('set -euo pipefail', 'set +e'),
            ('run: |', 'run: >'),
            ('        run: |', '        shell: sh\n        run: |'),
            ('        run: |', '        if: false\n        run: |'),
            ('          TRIPLE:', '          BASH_ENV: /outside\n          TRIPLE:'),
            ('checker_rc=0', 'checker_rc=1'),
            ('else checker_rc=$?; fi', 'else checker_rc=0; fi'),
            ('"${checker_rc}" > "${log}/exitcode.txt"', '0 > "${log}/exitcode.txt"'),
            ('cat "${log}/stdout.jsonl"', 'true'),
            ('cat "${log}/stderr.txt" >&2', 'true'),
            ('exit "${checker_rc}"', 'exit 0'),
        ]
        for separator in ('', '\n', '            # disabled continuation\n'):
            mutations.append((command, command.replace(
                ' > "${log}/stdout.jsonl"',
                ' \\\n' + separator + '            > "${log}/stdout.jsonl"', 1)))
        for job in ('prebuilt-x86', 'prebuilt-arm'):
            for before, after in mutations:
                with self.subTest(job=job, before=before, after=after):
                    self.assert_refused(self.mutate_step(job, name, before, after),
                                        self.RAW.format(job))

    def test_each_architecture_fetch_digest_and_pack_output_is_binding(self):
        fetch = 'Fetch the v1.10.0 baseline archive for the glibc comparison'
        for job, digest in (
                ('prebuilt-x86', 'cb412fbae9e8ba515de41dc31026c77d6c5e309693247bee26bb93c67d3c3543'),
                ('prebuilt-arm', '982b16da2d5f5ee7c274615895484fce36bd740052a14d59b66576dca496d7bb')):
            mutations = (
                (fetch, 'gh release download v1.10.0', 'gh release download latest'),
                (fetch, digest, '0' * 64),
                (fetch, '| sha256sum -c -', '| cat'),
                (fetch, 'echo "BASELINE_DIR=${root}/tree"', 'echo "BASELINE_DIR=${root}/download"'),
                ('Pack tarball + sha256', 'digest=$(sha256sum "${tarball}")', 'digest=' + '0' * 64),
                ('Pack tarball + sha256', 'echo "digest=${digest}"', 'echo "digest=unverified"'),
            )
            for name, before, after in mutations:
                with self.subTest(job=job, step=name, before=before):
                    self.assert_refused(self.mutate_step(job, name, before, after),
                                        self.STEP.format(job, name))

    def test_x86_toolchain_reader_build_and_consumer_are_exact_and_ordered(self):
        mutations = (
            ('Authenticate the dedicated toolchain reader',
             'auth@7c6bc770dae815cd3e89ee6cdf493a5fab2cc093', 'auth@' + '0' * 40),
            ('Authenticate the dedicated toolchain reader',
             'create_credentials_file: false', 'create_credentials_file: true'),
            ('Authenticate the dedicated toolchain reader',
             'export_environment_variables: false', 'export_environment_variables: true'),
            ('Authenticate the dedicated toolchain reader',
             'engine-release-toolchainreader@', 'release-writer@'),
            ('Build x86_64 in pinned Bookworm', 'test ! -L .github/engine-toolchain-image.txt', 'true'),
            ('Build x86_64 in pinned Bookworm', '@sha256:[0-9a-f]{64}', ':latest'),
            ('Build x86_64 in pinned Bookworm', 'bash scripts/build_prebuilt_bookworm.sh', 'cmake -B build'),
            ('Build x86_64 in pinned Bookworm',
             'SOURCE_SHA: ${{ inputs.dry_run && github.sha || needs.release.outputs.sha }}',
             'SOURCE_SHA: ${{ github.sha }}'),
            ('Consume packed x86_64 archive', '--consume ', ''),
            ('Consume packed x86_64 archive', '"${TARBALL}" "${SHASUM}"', '"other.tar.gz" "${SHASUM}"'),
        )
        for name, before, after in mutations:
            with self.subTest(step=name, before=before):
                self.assert_refused(self.mutate_step('prebuilt-x86', name, before, after),
                                    self.STEP.format('prebuilt-x86', name))
        consumer = self.step('prebuilt-x86', 'Consume packed x86_64 archive').rstrip('\n')
        retention = self.step('prebuilt-x86', 'Keep the verified tarball as a workflow artifact').rstrip('\n')
        before = consumer + '\n\n' + retention
        changed = in_job(self.split, 'prebuilt-x86', before, retention + '\n\n' + consumer)
        self.assert_refused(changed, 'release.yml prebuilt-x86 must retain exactly its reviewed ordered steps')

    def test_arm_eigen_configure_build_install_and_archive_steps_stay_applicable(self):
        mutations = (
            ('Install Eigen3 (Linux)', 'sudo apt-get install -y libeigen3-dev', 'true'),
            ('Assert Eigen3 3.4.0 on ARM', 'EIGEN_MAJOR_VERSION[[:space:]]+4',
             'EIGEN_MAJOR_VERSION[[:space:]]+3'),
            ('Configure', '-DEigen3_DIR:PATH=/usr/share/eigen3/cmake', '-DEigen3_DIR:PATH=/outside'),
            ('Configure', '-DFETCHCONTENT_FULLY_DISCONNECTED=ON', '-DFETCHCONTENT_FULLY_DISCONNECTED=OFF'),
            ('Build', 'cmake --build build -j 4', 'true'),
            ('Install to staging', 'cmake --install build', 'true'),
        )
        for name, before, after in mutations:
            with self.subTest(step=name):
                self.assert_refused(self.mutate_step('prebuilt-arm', name, before, after),
                                    self.STEP.format('prebuilt-arm', name))

    def test_upload_verifies_actual_archives_before_public_write(self):
        for before, after in (
                ('          GH_REPO: ${{ github.repository }}\n', ''),
                ('GH_REPO: ${{ github.repository }}', 'GH_REPO: pineforge-4pass/other')):
            with self.subTest(repository=after):
                self.assert_refused(self.mutate_step('upload', 'Upload to release', before, after),
                                    self.STEP.format('upload', 'Upload to release'))
        name = 'Verify both tarballs against build outputs'
        for before, after in (
                ('needs.prebuilt-x86.outputs.sha256', 'needs.prebuilt-arm.outputs.sha256'),
                ('needs.prebuilt-arm.outputs.sha256', 'steps.download.outputs.sha256'),
                ('| sha256sum --check --strict -', '| cat'),
                ('test ! -L "artifacts/x86/${X86_TARBALL}"', 'true'),
                ('test ! -L "artifacts/arm/${ARM_TARBALL}"', 'true'),
                ('set -euo pipefail', 'set +e'),
                ('"${X86_SHA256}" "artifacts/x86/${X86_TARBALL}"',
                 '"${X86_SHA256}" "artifacts/arm/${ARM_TARBALL}"'),
                ('"${ARM_SHA256}" "artifacts/arm/${ARM_TARBALL}"',
                 '"${ARM_SHA256}" "artifacts/x86/${X86_TARBALL}"')):
            with self.subTest(before=before):
                self.assert_refused(self.mutate_step('upload', name, before, after),
                                    self.STEP.format('upload', name))
        verify = self.step('upload', name).rstrip('\n')
        publish = self.step('upload', 'Upload to release').rstrip('\n')
        changed = in_job(self.split, 'upload', verify + '\n\n' + publish,
                         publish + '\n\n' + verify)
        self.assert_refused(changed, 'release.yml upload must retain exactly its reviewed ordered steps')
        for job, before, after in (
                ('upload', 'needs: [release, prebuilt-x86, prebuilt-arm]', 'needs: [release, prebuilt-x86]'),
                ('notify-hub', 'needs: [release, upload]', 'needs: [release, prebuilt-arm]')):
            self.assert_refused(in_job(self.split, job, before, after), self.HEADER.format(job))

    def test_split_permissions_tokens_shell_env_and_runner_boundaries_fail_closed(self):
        for job in ('prebuilt-x86', 'prebuilt-arm', 'upload'):
            for declaration in (
                    '    environment: release\n',
                    '    env:\n      TOKEN: ${{ secrets.PINEFORGE_APP_PRIVATE_KEY }}\n',
                    '    env:\n      TOKEN: ${{ secrets[inputs.secret_name] }}\n',
                    '    secrets: inherit\n',
                    '    container: ubuntu:24.04\n',
                    '    defaults:\n      run:\n        shell: sh\n',
                    '    env:\n      BASH_ENV: /outside\n',
                    '    env:\n      DOCKER_HOST: tcp://outside:2375\n',
                    '    env:\n      RUNNER_TEMP: /outside\n',
                    '    continue-on-error: true\n',
                    '    if: always()\n'):
                with self.subTest(job=job, declaration=declaration):
                    self.assert_refused(in_job(self.split, job, '    steps:\n',
                                               declaration + '    steps:\n'),
                                        self.HEADER.format(job))
                    body = _jobs(self.split)[job]
                    trailing = body.rstrip('\n') + '\n' + declaration + '\n'
                    self.assert_refused(in_job(self.split, job, body, trailing),
                                        self.HEADER.format(job))
            body = _jobs(self.split)[job]
            label, = ci_preflight._job_values(body, 'runs-on')
            for replacement in ('self-hosted', "'ubuntu-24.04'", '[ubuntu-24.04]'):
                with self.subTest(job=job, runner=replacement):
                    self.assert_refused(in_job(self.split, job, 'runs-on: ' + label,
                                               'runs-on: ' + replacement), self.HEADER.format(job))
            changed = in_job(self.split, job, '      contents: ', '      actions: ')
            self.assert_refused(changed, self.HEADER.format(job))
        for before, after in (
                ('permissions:\n  contents: read\n', 'permissions:\n  contents: write\n'),
                ('env:\n', 'defaults:\n  run:\n    shell: sh\nenv:\n'),
                ('env:\n', 'env:\n  PATH: /outside\n'),
                ('env:\n', 'env:\n  TOKEN: ${{ secrets.DEPLOY_TOKEN }}\n')):
            with self.subTest(workflow=after):
                self.assert_refused(self.split.replace(before, after, 1),
                                    'release.yml split prebuilt must retain its read-only workflow permissions, '
                                    'release-tag environment and default shell')
        for job in ('prebuilt-arm', 'upload'):
            changed = in_job(self.split, job, '      contents: ',
                             '      id-token: write\n      contents: ')
            self.assert_refused(changed, self.HEADER.format(job))
            finding = self.CREDENTIAL.format(job)
            self.assertIn(finding, ci_preflight.release_credential_findings(changed))
            self.assertIn(finding, ci_preflight.runner_findings({'release.yml': changed}))
            self.assertIn(finding, main_admission_data_findings(
                {'gke-pr.yml': self.gke, 'release.yml': changed}))


class ReleaseCountedBox(unittest.TestCase):
    """The box for libraries from counts stands in the release whole, or not at all."""

    def setUp(self):
        # These rules reach main before the box does (docs/ci.md), so the form that the
        # shipped workflow does not have is written here from the contract.
        shipped = (ROOT / '.github/workflows/release.yml').read_text()
        dispatch = ci_preflight.RELEASE_SPLIT_DISPATCH
        self.parts = {dispatch: dispatch + ci_preflight.RELEASE_COUNTED_INPUT,
                      **ci_preflight.RELEASE_COUNTED_STEP}
        self.without = self.whole = shipped
        for before, after in self.parts.items():
            if after in shipped:
                self.without = self.without.replace(after, before, 1)
            else:
                self.whole = self.whole.replace(before, after, 1)

    def findings(self, workflow):
        return (ci_preflight.release_prebuilt_workflow_findings(workflow)
                + ci_preflight.release_credential_findings(workflow)
                + ci_preflight.runner_findings({'release.yml': workflow}))

    def assert_refused(self, workflow, before, after):
        changed = workflow.replace(before, after, 1)
        self.assertNotEqual(changed, workflow)
        self.assertTrue(self.findings(changed))

    def test_all_of_the_box_or_nothing_of_it_is_admitted(self):
        for workflow in (self.whole, self.without):
            self.assertEqual(self.findings(workflow), [])
        for before, after in self.parts.items():
            with self.subTest(missing=after[-50:]):
                self.assert_refused(self.whole, after, before)
            with self.subTest(alone=after[-50:]):
                self.assert_refused(self.without, before, after)

    def test_a_box_that_is_ticked_by_itself_or_not_read_is_refused(self):
        entry = ci_preflight.RELEASE_COUNTED_INPUT
        for before, after in (
                (entry, entry.replace('default: false', 'default: true')),
                (entry, entry.replace('type: boolean', 'type: string')),
                ('COUNTED: ${{ inputs.counted }}', 'COUNTED: true'),
                # `tested` runs every C++ test, too: hours, so never in the release.
                ('COUNTED: ${{ inputs.counted }}', 'COUNTED: tested'),
                ('"${DRY_RUN}" "${COUNTED}"', '"${DRY_RUN}" true')):
            with self.subTest(after=after[-50:]):
                self.assert_refused(self.whole, before, after)


class ReleaseExtraFiles(unittest.TestCase):
    """The release builds the Mac archive and the live programs in jobs that nothing waits for."""

    def setUp(self):
        self.workflow = (ROOT / '.github/workflows/release.yml').read_text()

    def without(self, workflow, *jobs):
        for job in jobs:
            workflow = workflow.replace(f'  {job}:' + _jobs(workflow)[job], '', 1)
        return workflow

    def assert_refused(self, changed):
        self.assertNotEqual(changed, self.workflow)
        self.assertTrue(ci_preflight.release_prebuilt_workflow_findings(changed))
        self.assertTrue(ci_preflight.runner_findings({'release.yml': changed}))

    def test_every_set_is_admitted_and_no_other_job_waits_for_it(self):
        jobs = _jobs(self.workflow)
        extra_sets = ci_preflight.SPLIT_RELEASE_EXTRA_JOB_RUNNERS
        self.assertEqual(ci_preflight._release_extra_sets(jobs), list(extra_sets))
        self.assertEqual(ci_preflight.release_prebuilt_workflow_findings(self.workflow), [])
        self.assertEqual(ci_preflight.release_credential_findings(self.workflow), [])
        self.assertEqual(ci_preflight.runner_findings({'release.yml': self.workflow}), [])
        for extra in extra_sets.values():
            for job in jobs.keys() - extra.keys() - {'release'}:
                needs = set(ci_preflight._needs(jobs[job]))
                self.assertIn('release', needs)
                self.assertFalse(needs & extra.keys(), job)

    def test_a_release_without_one_of_the_sets_is_admitted(self):
        for name, extra in ci_preflight.SPLIT_RELEASE_EXTRA_JOB_RUNNERS.items():
            with self.subTest(without=name):
                changed = self.without(self.workflow, *extra)
                self.assert_refused(changed)  # its input is left over
                changed = changed.replace(ci_preflight.RELEASE_SPLIT_EXTRA_INPUTS[name], '', 1)
                self.assertEqual(ci_preflight.release_prebuilt_workflow_findings(changed), [])
                self.assertEqual(ci_preflight.runner_findings({'release.yml': changed}), [])

    def test_a_waiting_job_or_a_weakened_extra_job_is_refused(self):
        for job, before, after in (
                ('upload', 'prebuilt-arm]', 'prebuilt-arm, prebuilt-macos]'),
                ('upload', 'prebuilt-arm]', 'prebuilt-arm, prebuilt-live-x86]'),
                ('notify-hub', 'upload]', 'upload, upload-live]'),
                ('prebuilt-macos', 'runs-on: macos-26', 'runs-on: macos-latest'),
                ('prebuilt-macos', 'scripts/build_prebuilt_macos.sh', 'scripts/other.sh'),
                ('prebuilt-macos', '      contents: read', '      contents: write'),
                ('upload-macos', "needs.release.result == 'success'", 'true'),
                ('upload-macos', '| sha256sum --check --strict -', '| cat'),
                ('upload-macos', 'its build failed', 'all is well'),
                ('prebuilt-live-x86', 'runs-on: ubuntu-22.04', 'runs-on: ubuntu-24.04'),
                ('prebuilt-live-arm', 'runs-on: ubuntu-22.04-arm', 'runs-on: ubuntu-24.04-arm'),
                ('prebuilt-live-x86', '      contents: read', '      contents: write'),
                ('prebuilt-live-x86', 'ref: ${{ steps.feed.outputs.commit }}', 'ref: main'),
                ('prebuilt-live-arm', 'HEAD)" = "${FEED_COMMIT}"', 'HEAD)" != ""'),
                ('prebuilt-live-arm', 'scripts/build_prebuilt_live.sh', 'scripts/other.sh'),
                ('upload-live', "needs.release.result == 'success'", 'true'),
                ('upload-live', '| sha256sum --check --strict -', '| cat'),
                ('upload-live', 'their build failed', 'all is well')):
            with self.subTest(job=job, before=before):
                self.assert_refused(in_job(self.workflow, job, before, after))
        for name, extra in ci_preflight.SPLIT_RELEASE_EXTRA_JOB_RUNNERS.items():
            for job in extra:
                with self.subTest(missing=job):
                    self.assert_refused(self.without(self.workflow, job))
            with self.subTest(input=name):
                self.assert_refused(self.workflow.replace(f'      {name}_build_fails:\n', '      other:\n', 1))

    def test_the_feed_comes_from_one_fixed_commit(self):
        self.assertRegex((ROOT / '.github/live-feed-commit.txt').read_text(), r'\A[0-9a-f]{40}\n\Z')

    def test_only_an_archive_with_the_sum_of_its_build_is_added(self):
        script = job_script(self.workflow, 'upload-live', 'Verify the live programs against the build outputs')
        name = 'pineforge-live-v2.0.0-linux-x86_64.tar.gz'
        digest = hashlib.sha256(b'programs').hexdigest()
        for content, result, passes in ((b'programs', 'success', True), (b'others', 'success', False),
                                        (None, 'success', False), (None, 'failure', True)):
            with self.subTest(content=content, result=result), tempfile.TemporaryDirectory() as folder:
                live = Path(folder) / 'artifacts/live'
                live.mkdir(parents=True)
                if content:
                    (live / name).write_bytes(content)
                ran = subprocess.run(['bash', '-c', script], cwd=folder, capture_output=True, text=True, env={
                    'PATH': os.environ['PATH'], 'TAG': 'v2.0.0', 'X86_RESULT': result, 'X86_SHA256': digest,
                    'ARM_RESULT': 'failure', 'ARM_SHA256': ''})
                self.assertEqual(ran.returncode == 0, passes, ran.stdout + ran.stderr)
                if passes and content:
                    self.assertEqual((live / (name + '.sha256')).read_text(), f'{digest}  {name}\n')

    def test_the_notes_name_missing_live_programs_while_their_build_has_failed(self):
        script = job_script(self.workflow, 'upload-live', 'Say which live programs this release does not have')
        x86, arm = (f'This release has no ready live programs for Linux on {kind}; their build failed.\n'
                    for kind in ('x86_64', 'arm64'))
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            page, summary, edits = root / 'page.md', root / 'summary.md', root / 'edits'
            stand_in = root / 'gh'
            stand_in.write_text('#!/bin/bash\nif [[ "$2" == view ]]; then cat page.md; exit; fi\n'
                                'cp "$5" page.md\necho "$2 $3" >> edits\n')
            stand_in.chmod(0o755)

            def say(x86_result, arm_result, dry_run='false'):
                summary.write_text('')
                subprocess.run(['bash', '-c', script], cwd=root, check=True, env={
                    'PATH': f'{root}:{os.environ["PATH"]}', 'TAG': 'v2.0.0', 'DRY_RUN': dry_run,
                    'X86_RESULT': x86_result, 'ARM_RESULT': arm_result, 'GITHUB_STEP_SUMMARY': str(summary)})
                return page.read_text(), summary.read_text(), edits.read_text().count('edit v2.0.0\n')

            page.write_text('Changes\n')
            edits.write_text('')
            self.assertEqual(say('failure', 'cancelled', dry_run='true'), ('Changes\n', x86 + arm, 0))
            self.assertEqual(say('success', 'failure'), ('Changes\n\n' + arm, arm, 1))
            self.assertEqual(say('success', 'failure'), ('Changes\n\n' + arm, arm, 1))
            self.assertEqual(say('success', 'success'), ('Changes\n\n', '', 2))


class LiveProgramChecks(unittest.TestCase):
    """scripts/check_live_programs.py, on tables of readelf and with stand-ins for the programs."""

    TABLE = '''Dynamic section at offset 0x5a1c80 contains 32 entries:
  Tag        Type                         Name/Value
 0x0000000000000001 (NEEDED)             Shared library: [libstdc++.so.6]
 0x0000000000000001 (NEEDED)             Shared library: [libm.so.6]
 0x0000000000000001 (NEEDED)             Shared library: [libgcc_s.so.1]
 0x0000000000000001 (NEEDED)             Shared library: [libc.so.6]
 0x0000000000000001 (NEEDED)             Shared library: [ld-linux-x86-64.so.2]

Version needs section '.gnu.version_r' contains 2 entries:
 Addr: 0x0000000000003d10  Offset: 0x003d10  Link: 7 (.dynstr)
  000000: Version: 1  File: libstdc++.so.6  Cnt: 1
  0x0010:   Name: GLIBCXX_3.4.29  Flags: none  Version: 21
  0x0020: Version: 1  File: libc.so.6  Cnt: 2
  0x0030:   Name: GLIBC_2.35  Flags: none  Version: 20
  0x0040:   Name: GLIBC_2.4  Flags: none  Version: 13
'''

    def test_a_program_needs_the_runtime_of_the_oldest_system_only(self):
        self.assertEqual(check_live_programs.system_findings(self.TABLE), [])
        for before, after, findings in (
                ('[libm.so.6]', '[libcurl.so.4]', ['needs libcurl.so.4']),
                ('[libm.so.6]', '[libssl.so.3]', ['needs libssl.so.3']),
                ('GLIBC_2.35', 'GLIBC_2.38', ['needs GLIBC_2.38, but glibc 2.35 has to do']),
                ('GLIBC_2.4 ', 'GLIBC_PRIVATE ', ['needs GLIBC_PRIVATE, but glibc 2.35 has to do'])):
            with self.subTest(after=after):
                self.assertEqual(check_live_programs.system_findings(self.TABLE.replace(before, after)), findings)
        self.assertTrue(check_live_programs.system_findings('There is no dynamic section in this file.\n'))

    def test_a_strangers_play_counts_what_reached_the_ledger(self):
        interpreter = f'#!{sys.executable}\n'
        feed = interpreter + ('import sys\nif sys.argv[1] == "run":\n    print("price\\n" * %d, end="")\n'
                              '    sys.exit(%d)\n')
        live = interpreter + '''import json, sqlite3, sys
options = dict(zip(sys.argv[2::2], sys.argv[3::2]))
if sys.argv[1] == 'run':
    prices = sys.stdin.read().splitlines()
    with sqlite3.connect(options['--ledger']) as book:
        book.execute('CREATE TABLE inputs(price)')
        book.executemany('INSERT INTO inputs VALUES(?)', [(price,) for price in prices])
    print(json.dumps({'inputs_committed': len(prices)}))
elif sys.argv[1] == 'actions':
    print('order')
'''
        exchange = '''VENUES = {'any': ('exchange', 'market', 'SYMBOL')}
def candle(minute):
    return minute
class MockServer:
    venue, server_address = 'any', ('127.0.0.1', 1)
    def __init__(self, scripts):
        pass
    def serve_forever(self):
        pass
'''
        for prices, code, compiler, said in (
                (3, 0, None, '3 recorded prices went through both programs into the ledger, and 1 order came out'),
                (2, 0, None, 'pineforge-live counts 2 prices, and its ledger holds 2 prices and 1 orders'),
                (3, 20, None, 'pineforge-feed ended with 20 and pineforge-live with 0'),
                (3, 0, 'g++', 'a stranger has no compiler, but here is g++')):
            with self.subTest(said=said), tempfile.TemporaryDirectory() as folder:
                root = Path(folder)
                for name, text in (('programs/bin/pineforge-feed', feed % (prices, code)),
                                   ('programs/bin/pineforge-live', live),
                                   ('exchange/mock_venue.py', exchange),
                                   (f'path/{compiler or "other"}', interpreter)):
                    (root / name).parent.mkdir(parents=True, exist_ok=True)
                    (root / name).write_text(text)
                    (root / name).chmod(0o755)
                with tarfile.open(root / 'programs.tar.gz', 'w:gz') as archive:
                    archive.add(root / 'programs', 'programs')
                ran = subprocess.run(
                    [sys.executable, '-B', str(ROOT / 'scripts/check_live_programs.py'), 'play',
                     str(root / 'programs.tar.gz'), str(root / 'exchange'), 'strategy.so'],
                    env={'PATH': str(root / 'path')}, capture_output=True, text=True)
                self.assertEqual(ran.returncode == 0, said.startswith('3 recorded'), ran.stderr)
                self.assertIn(said, ran.stdout + ran.stderr)


class GkeSmokeOutputAdmission(unittest.TestCase):
    """Four smoke steps and an optional collector retain the admitted identity."""

    COLLECTOR = '''      - name: Retain PR smoke test output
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
    LAYOUT = 'gke-pr.yml {} must retain exactly its four smoke steps and optional pinned final output collector'
    COLLECTOR_FINDING = 'gke-pr.yml {} must retain the pinned always-upload PR smoke output collector'
    SHIPPED_RETENTION = 'gke-pr.yml {} must ship the pinned final PR smoke output collector'

    def setUp(self):
        path = ROOT / '.github/workflows/gke-pr.yml'
        fixture = ROOT / 'scripts/fixtures/ci_preflight/gke_pr_legacy.yml'
        announce_compare_fixture_paths(path, fixture)
        data = fixture.read_bytes()
        self.assertEqual(hashlib.sha256(data).hexdigest(),
                         '21025075090a0a40bfd7360e54a36a0c9bbac9bb8109fbbaa86edce347c27b87')
        self.original = legacy_gke_arm_smoke(data.decode('utf-8'))
        self.shipped = path.read_text(encoding='utf-8')
        for job in ('build', 'build-debug'):
            self.assertEqual(len(ci_preflight._steps(_jobs(self.original)[job])), 4)

    def with_collectors(self, jobs=('build', 'build-debug')):
        workflow = self.original
        for job in jobs:
            body = _jobs(workflow)[job]
            workflow = in_job(workflow, job, body, body.rstrip('\n') + '\n' + self.COLLECTOR + '\n')
        return workflow

    def assert_refused(self, changed, finding):
        self.assertIn(finding, gke_admit_workflow_findings(changed))
        self.assertIn(finding, main_admission_data_findings({'gke-pr.yml': changed}))

    def assert_shipped_retention(self, workflow):
        """Pin the shipped collectors while admission still accepts four steps."""
        jobs = _jobs(workflow)
        for job in ('build', 'build-debug'):
            steps = ci_preflight._steps(jobs.get(job, ''))
            finding = self.SHIPPED_RETENTION.format(job)
            self.assertEqual(len(steps), 5, finding)
            self.assertEqual(steps[-1].rstrip('\n'), self.COLLECTOR.rstrip('\n'), finding)

    def test_shipped_workflow_retains_both_final_collectors(self):
        self.assert_shipped_retention(self.shipped)
        for job in ('build', 'build-debug'):
            with self.subTest(missing_collector=job):
                changed = in_job(self.shipped, job, self.COLLECTOR.rstrip('\n'), '')
                self.assertNotEqual(changed, self.shipped)
                with self.assertRaisesRegex(AssertionError, re.escape(self.SHIPPED_RETENTION.format(job))):
                    self.assert_shipped_retention(changed)

    def test_exact_four_or_five_steps_are_admitted_independently_in_both_jobs(self):
        self.assertEqual(gke_admit_workflow_findings(self.shipped), [])
        self.assertEqual(main_admission_data_findings({'gke-pr.yml': self.shipped}), [])
        for jobs in ((), ('build',), ('build-debug',), ('build', 'build-debug')):
            with self.subTest(collectors=jobs):
                workflow = self.with_collectors(jobs)
                self.assertEqual(gke_admit_workflow_findings(workflow), [])
                self.assertEqual(main_admission_data_findings({'gke-pr.yml': workflow}), [])

    def test_each_collector_field_and_extra_execution_key_is_binding(self):
        workflow = self.shipped
        self.assert_shipped_retention(workflow)
        for job in ('build', 'build-debug'):
            for before, after in (
                    ('Retain PR smoke test output', 'Upload logs'),
                    ('ea165f8d65b6e75b540449e92b4886f43607fa02', '0' * 40),
                    ('if: always()', 'if: success()'),
                    ('        if: always()\n', ''),
                    ('            build/ctest-junit.xml\n', ''),
                    ('            build/Testing/Temporary/LastTest.log\n', ''),
                    ('build/ctest-junit.xml', 'build/*.xml'),
                    ('build/Testing/Temporary/LastTest.log', 'build/Testing/Temporary/'),
                    ('${{ github.job }}', '${{ github.sha }}'),
                    ('-${{ github.run_id }}', ''),
                    ('-${{ github.run_attempt }}', ''),
                    ('retention-days: 3', 'retention-days: 7'),
                    ('if-no-files-found: warn', 'if-no-files-found: error'),
                    ('        with:\n', '        continue-on-error: true\n        with:\n'),
                    ('        with:\n', '        run: true\n        with:\n'),
                    ('        with:\n', '        env:\n          BASH_ENV: /outside\n        with:\n'),
                    ('          path: |\n', '          path: >\n')):
                with self.subTest(job=job, before=before, after=after):
                    collector = self.COLLECTOR.rstrip('\n')
                    changed = in_job(workflow, job, collector, collector.replace(before, after, 1))
                    self.assertNotEqual(changed, workflow)
                    with self.assertRaisesRegex(AssertionError, re.escape(self.SHIPPED_RETENTION.format(job))):
                        self.assert_shipped_retention(changed)
                    self.assert_refused(changed, self.COLLECTOR_FINDING.format(job))

    def test_collector_position_extra_steps_and_missing_producers_are_refused(self):
        workflow = self.shipped
        self.assert_shipped_retention(workflow)
        for job in ('build', 'build-debug'):
            old_steps = ci_preflight._steps(_jobs(self.original)[job])
            for step in old_steps:
                with self.subTest(job=job, missing_old_step=step.splitlines()[0]):
                    self.assert_refused(in_job(self.original, job, step, ''),
                                        self.LAYOUT.format(job))
            added = in_job(self.original, job, '    steps:\n',
                           '    steps:\n      - run: true\n')
            self.assert_refused(added, self.LAYOUT.format(job))
            body = _jobs(workflow)[job]
            steps = ci_preflight._steps(body)
            collector = steps[-1].rstrip('\n')
            verify = steps[-2].rstrip('\n')
            for position in range(4):
                with self.subTest(job=job, collector_position=position):
                    moved = body.replace(collector, '', 1)
                    moved = moved.replace(steps[position], collector + '\n' + steps[position], 1)
                    changed = in_job(workflow, job, body, moved)
                    self.assertNotEqual(changed, workflow)
                    with self.assertRaisesRegex(AssertionError, re.escape(self.SHIPPED_RETENTION.format(job))):
                        self.assert_shipped_retention(changed)
                    self.assert_refused(changed, self.LAYOUT.format(job))
            for before, after in (
                    (collector, collector + '\n' + collector),
                    (collector, collector + '\n      - run: true'),
                    (steps[1], ''),
                    (verify, ''),
                    (collector, '      - run: true')):
                with self.subTest(job=job, replacement=after[:100]):
                    changed = in_job(workflow, job, before, after)
                    self.assert_refused(changed, self.LAYOUT.format(job))

    def test_old_and_new_forms_keep_producer_head_and_failure_semantics(self):
        for workflow in (self.original, self.with_collectors()):
            for job, build_type in (('build', 'Release'), ('build-debug', 'Debug')):
                for before, after, finding in (
                        ('--target pineforge_pr_smoke', '--target pineforge',
                         f'gke-pr.yml {job} must run its complete fast {build_type} smoke'),
                        ('--no-tests=error', '--no-tests=ignore',
                         f'gke-pr.yml {job} must run its complete fast {build_type} smoke'),
                        ('--output-junit build/ctest-junit.xml', '--output-junit elsewhere.xml',
                         f'gke-pr.yml {job} must run its complete fast {build_type} smoke'),
                        ('--output-junit build/ctest-junit.xml', '--output-junit build/ctest-junit.xml || true',
                         f'gke-pr.yml {job} must run its complete fast {build_type} smoke'),
                        ('ref: ${{ needs.admit.outputs.head_sha }}', 'ref: ${{ github.sha }}',
                         f'gke-pr.yml {job} checkout must use the admitted immutable head'),
                        ('persist-credentials: false', 'persist-credentials: true',
                         f'gke-pr.yml {job} checkout must use the admitted immutable head'),
                        ('      - name: Verify ' + build_type,
                         '      - name: Verify ' + build_type + '\n        continue-on-error: true',
                         self.LAYOUT.format(job)),
                        ('      - name: Verify ' + build_type,
                         '      - name: Verify ' + build_type + '\n        shell: sh',
                         self.LAYOUT.format(job)),
                        ('    steps:\n', '    env:\n      BASH_ENV: /outside\n    steps:\n',
                         self.LAYOUT.format(job)),
                        ('    steps:\n', '    defaults:\n      run:\n        shell: sh\n    steps:\n',
                         self.LAYOUT.format(job)),
                        ('    steps:\n', '    continue-on-error: true\n    steps:\n',
                         self.LAYOUT.format(job))):
                    with self.subTest(steps=len(ci_preflight._steps(_jobs(workflow)[job])),
                                      job=job, before=before):
                        self.assert_refused(in_job(workflow, job, before, after), finding)


class AbiPinGuardStage(unittest.TestCase):
    """The abi-pin-guard stage, taken from the preflight plan and run on real commit pairs.

    Each case clones a repository whose first commit holds this checkout's own
    boundary files, commits one real edit of them, and runs the stage the plan
    names through run_checks, under the pull request event of that pair.
    """
    NAME = 'abi-pin-guard'
    HEADER = 'include/pineforge/pineforge.h'
    RUNTIME = 'src/c_abi.cpp'
    ENGINE = 'include/pineforge/engine.hpp'
    HOST = 'include/pineforge/native_host.hpp'
    CONSUMER = 'src/native_execution_consumer.hpp'
    ADAPTER_HOST = 'include/pineforge/source/pine_strategy_host.hpp'
    PROBE = 'tests/test_abi_layout_probe.cpp'
    PINS = 'tests/stream_engine_layout_pins.inc'
    MEASURED = 'tests/test_stream_engine_layout.cpp'
    LANE = 'tests/lanes.d/stream-engine-layout.cmake'
    SCRIPTS = ('scripts/check_abi_pin_guard.py', 'scripts/git_main_base.py')
    ABI = 'PF_ABI_VERSION'
    STREAM = 'PF_STREAM_ENGINE_LAYOUT_VERSION'
    RULES = ('c-abi', 'stream-layout', 'stream-pins')
    SIZE_PIN = 'static_assert(sizeof(pf_metrics_t) == 768, "pf_metrics_t size moved");'
    WIDE_PIN = '               && offsetof(pf_cache_policy_v1, entries) == 16'
    # pf_version_t is returned by value and stored nowhere: a C ABI type only.
    VERSION_FIELD = '    int         patch;       /**< Patch version. */\n'
    # pf_equity_point_t is also what the engine stores its equity curve in.
    POINT_FIELD = ('    double  open_profit;   /**< Mark-to-market open P&L at bar close, '
                   "before any fees. Pine: at the point's price; "
                   'paid entries are in net_profit. */\n')
    ENGINE_MEMBER = '    double position_qty_ = 0.0;\n'
    NOT_COMPARED = (1, 'not_compared', 2)
    _area = None
    _seed = None

    @classmethod
    def tearDownClass(cls):
        if cls._area is not None:
            cls._area.cleanup()
        cls._area = cls._seed = None

    @staticmethod
    def git(repo, *args):
        environment = {key: value for key, value in os.environ.items()
                       if not key.startswith('GIT_')}
        result = subprocess.run(
            ['git', '-C', str(repo), '-c', 'user.name=Test',
             '-c', 'user.email=test@example.invalid', '-c', 'commit.gpgSign=false',
             '-c', f'core.hooksPath={os.devnull}', '-c', 'advice.detachedHead=false', *args],
            capture_output=True, text=True, env=environment)
        if result.returncode:
            raise AssertionError(f'git {" ".join(args)} failed: {result.stderr}')
        return result.stdout.strip()

    @classmethod
    def seed(cls):
        """One repository per test process: the tracked boundary files, as committed here."""
        if cls._seed is None:
            cls._area = tempfile.TemporaryDirectory(prefix='pineforge-abi-pin-guard-')
            seed = Path(cls._area.name) / 'seed'
            seed.mkdir()
            listed = subprocess.run(
                ['git', '-C', str(ROOT), 'ls-files', '-z', '--', 'include', 'src', 'runner',
                 'CMakeLists.txt', cls.PROBE, cls.PINS], capture_output=True, check=True).stdout
            paths = [os.fsdecode(path) for path in listed.split(b'\0') if path]
            for needed in (cls.HEADER, cls.RUNTIME, cls.ENGINE, cls.HOST, cls.CONSUMER,
                           cls.ADAPTER_HOST, cls.PROBE, cls.PINS):
                if needed not in paths:
                    raise AssertionError(f'{needed} is not a tracked file of this checkout')
            for path in [*paths, *cls.SCRIPTS]:
                target = seed / path
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(ROOT / path, target)
            cls.git(seed, 'init', '-q', '--initial-branch=main')
            cls.git(seed, 'add', '-A')
            cls.git(seed, 'commit', '-q', '-m', 'Seed: the boundary files of this checkout')
            cls._seed = seed
        return cls._seed

    def stage(self, source, tier='fast'):
        entries = [entry for entry in check_commands(source, source / 'build-ci-preflight', tier=tier)
                   if entry[0] == self.NAME]
        self.assertEqual(
            [entry[0] for entry in entries], [self.NAME],
            f'the {tier} preflight plan must hold exactly one {self.NAME} stage: without it a '
            'change of a pinned layout reaches main with its stamp unchanged')
        self.assertEqual(tuple(entries[0]), (self.NAME, [
            sys.executable, str(source / 'scripts/check_abi_pin_guard.py')]))
        return entries[0]

    def repository(self):
        """A clone of the seed; returns it with the seed commit, the base of every pair."""
        self.stage(ROOT)
        area = Path(tempfile.mkdtemp(prefix='pineforge-abi-pin-case-'))
        self.addCleanup(shutil.rmtree, area, True)
        repo = area / 'repo'
        self.git(area, 'clone', '-q', str(self.seed()), str(repo))
        return repo, self.git(repo, 'rev-parse', 'HEAD')

    def edit(self, repo, path, old, new):
        target = repo / path
        text = target.read_text(encoding='utf-8')
        self.assertEqual(text.count(old), 1, f'{path}: expected exactly one {old!r}')
        target.write_text(text.replace(old, new), encoding='utf-8')

    def stamp_line(self, repo, name):
        text = (repo / self.HEADER).read_text(encoding='utf-8')
        lines = re.findall(r'^#define ' + name + r' [0-9]+u?$', text, re.MULTILINE)
        self.assertEqual(len(lines), 1, name)
        return lines[0], int(re.search(r'[0-9]+', lines[0].rsplit(' ', 1)[1]).group(0))

    def move_stamp(self, repo, name, by=1, pins=True):
        """Move a stamp in the header; the stream stamp takes its pins' stamp row along."""
        line, value = self.stamp_line(repo, name)
        suffix = 'u' if line.endswith('u') else ''
        self.edit(repo, self.HEADER, line + '\n', f'#define {name} {value + by}{suffix}\n')
        if name == self.STREAM and pins:
            self.edit(repo, self.PINS, f'PF_STREAM_LAYOUT_STAMP({value}u)\n',
                      f'PF_STREAM_LAYOUT_STAMP({value + by}u)\n')
        return value + by

    def pin_rows(self, repo):
        """Every size and member row of the pin file, as written."""
        rows = re.findall(r'^PF_STREAM_LAYOUT_(?:SIZE|MEMBER)\([^()\n]*\)$',
                          (repo / self.PINS).read_text(encoding='utf-8'), re.MULTILINE)
        self.assertGreater(len(rows), 2, 'the pin file holds no rows to edit')
        return rows

    def pin_row(self, repo, start):
        """The one pin row that begins with `start`."""
        rows = [row for row in self.pin_rows(repo) if row.startswith(start)]
        self.assertEqual(len(rows), 1, start)
        return rows[0]

    def repin(self, repo, start, by=8, last=True):
        """Add `by` to the last number of one pin row (a member's size, a class's size),
        or with last=False to the number before it (a member's offset)."""
        row = self.pin_row(repo, start)
        numbers = list(re.finditer(r'(?<=, )[0-9]+(?=[,)])', row))
        number = numbers[-1 if last else -2]
        changed = row[:number.start()] + str(int(number.group(0)) + by) + row[number.end():]
        self.edit(repo, self.PINS, row + '\n', changed + '\n')

    def commit(self, repo, message='Change one boundary file'):
        self.git(repo, 'add', '-A')
        self.git(repo, 'commit', '-q', '-m', message)
        return self.git(repo, 'rev-parse', 'HEAD')

    def pull_request(self, repo, base, head, name='pull_request_target'):
        path = repo.parent / 'event.json'
        path.write_text(json.dumps({'pull_request': {'base': {'sha': base}, 'head': {'sha': head}}}))
        return {'GITHUB_EVENT_NAME': name, 'GITHUB_EVENT_PATH': str(path)}

    def run_stage(self, repo, environment):
        """Run the plan's own stage in repo; returns the preflight code, the stage row and its log."""
        entry = self.stage(repo)
        output = repo.parent / f'logs-{len(list(repo.parent.iterdir()))}'
        with mock.patch.dict(os.environ, environment):
            for key in ('GITHUB_EVENT_NAME', 'GITHUB_EVENT_PATH', 'PINEFORGE_DOC_REVERT_BASE'):
                if key not in environment:
                    os.environ.pop(key, None)
            with contextlib.redirect_stdout(io.StringIO()):
                code = run_checks([entry], output, source=repo)
        summary = json.loads((output / 'preflight-summary.json').read_text())
        rows = [(row['name'], row['status'], row['exitCode'], row['advisory'])
                for row in summary['stages']]
        self.assertEqual([row[0] for row in rows], [self.NAME], summary)
        self.assertIs(rows[0][3], False)
        return (code, rows[0][1], rows[0][2]), (output / (self.NAME + '.log')).read_text()

    def judge(self, *changes, stamps=(), arrange=None):
        """Commit the edits and the named stamp raises on the seed; judge that pair as a pull request."""
        repo, base = self.repository()
        if arrange is not None:
            arrange(repo)
            base = self.commit(repo, 'Arrange the base declaration')
        for change in changes:
            change(repo)
        for name in stamps:
            self.move_stamp(repo, name)
        head = self.commit(repo)
        outcome, log = self.run_stage(repo, self.pull_request(repo, base, head))
        self.assertIn(f'abi pin guard: range base={base} head={head} merge_base={base} head_tree=',
                      log)
        self.assertIn('from=pull_request_target event', log)
        return outcome, log

    def assert_refused(self, result, rule, stamp, also=()):
        """The named rule owes its stamp, and no rule outside `also` fails beside it."""
        outcome, log = result
        self.assertEqual(outcome, (1, 'failed', 1), log)
        for owing in (rule, *also):
            self.assertRegex(log, rf'(?m)^abi pin guard: FAIL {owing}: [1-9][0-9]* layout '
                                  rf'change\(s\) need {stamp} raised above [0-9]+; it is still '
                                  rf'[0-9]+$')
        for other in self.RULES:
            if other != rule and other not in also:
                self.assertNotIn(f'FAIL {other}: ', log)
        self.assertNotIn('abi pin guard: OK', log)

    def assert_passed(self, result, changes=None):
        outcome, log = result
        self.assertEqual(outcome, (0, 'passed', 0), log)
        self.assertIn('abi pin guard: OK', log.splitlines())
        self.assertNotIn('FAIL', log)
        self.assertNotIn('NOT COMPARED', log)
        if changes is not None:
            # One summary line per rule; `changes` names the rules that saw any.
            counted = dict(re.findall(
                r'^abi pin guard: ([a-z-]+): [A-Z_]+ base=[0-9]+ head=[0-9]+; .*; '
                r'changes=([0-9]+)$', log, re.MULTILINE))
            self.assertLessEqual(set(self.RULES), set(counted), log)
            self.assertEqual({rule: int(count) for rule, count in counted.items() if int(count)},
                             changes, log)

    # -- the edits ---------------------------------------------------------
    def move_size_pin(self, repo):
        self.edit(repo, self.RUNTIME, self.SIZE_PIN, self.SIZE_PIN.replace('== 768', '== 776'))

    def add_struct_field(self, repo):
        self.edit(repo, self.HEADER, self.VERSION_FIELD,
                  self.VERSION_FIELD + '    int         build;\n')

    def add_stored_struct_field(self, repo):
        self.edit(repo, self.HEADER, self.POINT_FIELD,
                  self.POINT_FIELD + '    double  realized_profit;\n')

    def add_engine_member(self, repo):
        self.edit(repo, self.ENGINE, self.ENGINE_MEMBER,
                  self.ENGINE_MEMBER + '    double position_qty_shadow_ = 0.0;\n')

    def touch_readme(self, repo):
        (repo / 'NOTES.md').write_text('A file outside both boundaries.\n')

    # -- the stage and its route ------------------------------------------------
    def test_abi_pin_guard_is_one_binding_stage_of_the_fast_and_full_tiers(self):
        for tier in ('fast', 'all'):
            self.assertEqual(len(self.stage(ROOT, tier)), 2, 'a third element declares advisory')
        for tier in ('slow', 'github-only'):
            self.assertNotIn(self.NAME, [entry[0] for entry in check_commands(ROOT, tier=tier)])

    def test_abi_pin_guard_boundary_files_always_select_the_fast_pull_request_tier(self):
        import ci_docs_only
        self.stage(ROOT)
        workflow = (ROOT / '.github/workflows/gke-pr.yml').read_text()
        self.assertEqual(workflow.count('          TIER: ' + ci_preflight.GKE_PREFLIGHT_TIER + '\n'), 1)
        self.assertEqual(workflow.count(
            '        run: python3 scripts/ci_preflight.py --output-dir build-ci-preflight '
            '--tier "$TIER"\n'), 1)
        for path in (self.HEADER, self.RUNTIME, self.ENGINE, self.CONSUMER):
            with self.subTest(path=path):
                docs_only, github_only, _ = ci_docs_only.classify_paths([path])
                self.assertEqual((docs_only, github_only), (False, False))
                docs_only, github_only, _ = ci_docs_only.classify_paths(
                    ['docs/ci.md', '.github/workflows/gke-pr.yml', path])
                self.assertEqual((docs_only, github_only), (False, False))

    # -- (A) size and offset pins of src/c_abi.cpp -----------------------------------
    def test_abi_pin_guard_refuses_a_changed_size_pin_without_the_abi_stamp(self):
        result = self.judge(self.move_size_pin)
        self.assert_refused(result, 'c-abi', self.ABI)
        for state, size in (('removed', 768), ('added', 776)):
            self.assertRegex(result[1], rf'(?m)^abi pin guard: c-abi change: src/c_abi\.cpp: '
                                        rf'pin {state}: sizeof \( pf_metrics_t \) == {size}$')

    def test_abi_pin_guard_accepts_a_changed_size_pin_with_a_higher_abi_stamp(self):
        self.assert_passed(self.judge(self.move_size_pin, stamps=(self.ABI,)), changes={'c-abi': 2})

    def test_abi_pin_guard_refuses_a_removed_pin(self):
        result = self.judge(lambda repo: self.edit(repo, self.RUNTIME, self.SIZE_PIN + '\n', ''))
        self.assert_refused(result, 'c-abi', self.ABI)
        self.assertIn('pin removed: sizeof ( pf_metrics_t ) == 768', result[1])
        self.assertNotIn('pin added', result[1])

    def test_abi_pin_guard_refuses_an_added_pin(self):
        added = ('static_assert(offsetof(pf_equity_point_t, open_profit) == 16,\n'
                 '              "pf_equity_point_t::open_profit offset moved");\n')
        result = self.judge(lambda repo: self.edit(repo, self.RUNTIME, self.SIZE_PIN + '\n',
                                                   self.SIZE_PIN + '\n' + added))
        self.assert_refused(result, 'c-abi', self.ABI)
        self.assertIn('pin added: offsetof ( pf_equity_point_t , open_profit ) == 16', result[1])
        self.assertNotIn('pin removed', result[1])

    def test_abi_pin_guard_refuses_a_change_inside_a_pin_that_spans_lines(self):
        result = self.judge(lambda repo: self.edit(
            repo, self.RUNTIME, self.WIDE_PIN, self.WIDE_PIN.replace('== 16', '== 24')))
        self.assert_refused(result, 'c-abi', self.ABI)
        self.assertIn('&& offsetof ( pf_cache_policy_v1 , entries ) == 24', result[1])

    def test_abi_pin_guard_refuses_a_pin_moved_onto_an_alias_of_its_type(self):
        aliased = ('using metrics_twin = pf_metrics_t;\n'
                   'static_assert(sizeof(metrics_twin) == 768, "pf_metrics_t size moved");')
        result = self.judge(lambda repo: self.edit(repo, self.RUNTIME, self.SIZE_PIN, aliased))
        self.assert_refused(result, 'c-abi', self.ABI)
        self.assertIn('pin removed: sizeof ( pf_metrics_t ) == 768', result[1])

    def test_abi_pin_guard_accepts_a_pin_reflowed_commented_and_reworded(self):
        reflowed = ('static_assert(\n'
                    '    sizeof(pf_metrics_t)  // the composite metrics block\n'
                    '        == 768,\n'
                    '    "pf_metrics_t no longer has its pinned size");')
        self.assert_passed(self.judge(lambda repo: self.edit(repo, self.RUNTIME, self.SIZE_PIN,
                                                             reflowed)), changes={})

    # -- (A) fields of the pf_* structs of pineforge.h -------------------------------
    def test_abi_pin_guard_refuses_an_added_struct_field_without_the_abi_stamp(self):
        result = self.judge(self.add_struct_field)
        self.assert_refused(result, 'c-abi', self.ABI)
        self.assertIn('c-abi change: include/pineforge/pineforge.h: pf_version_t: '
                      'members changed', result[1])

    def test_abi_pin_guard_accepts_an_added_struct_field_with_a_higher_abi_stamp(self):
        result = self.judge(self.add_struct_field, stamps=(self.ABI,))
        self.assert_passed(result, changes={'c-abi': 2})
        self.assertIn('pf_version_t: members changed', result[1])

    def test_abi_pin_guard_refuses_a_renamed_struct_field(self):
        old = '    int         minor;       /**< Minor version. */'
        result = self.judge(lambda repo: self.edit(repo, self.HEADER, old,
                                                   old.replace('minor; ', 'middle;')))
        self.assert_refused(result, 'c-abi', self.ABI)
        self.assertIn('pf_version_t: members changed', result[1])

    def test_abi_pin_guard_needs_both_stamps_for_a_struct_the_engine_stores(self):
        with self.subTest(raised='neither'):
            outcome, log = self.judge(self.add_stored_struct_field)
            self.assertEqual(outcome, (1, 'failed', 1), log)
            self.assertIn('c-abi change: include/pineforge/pineforge.h: pf_equity_point_t: '
                          'members changed', log)
            self.assertRegex(log, r'(?m)^abi pin guard: stream-layout change: '
                                  r'include/pineforge/pineforge\.h: pf_equity_point_s: '
                                  r'layout changed$')
            self.assertIn('FAIL c-abi: ', log)
            self.assertIn('FAIL stream-layout: ', log)
        with self.subTest(raised=self.ABI):
            self.assert_refused(self.judge(self.add_stored_struct_field, stamps=(self.ABI,)),
                                'stream-layout', self.STREAM)
        with self.subTest(raised='both'):
            self.assert_passed(self.judge(self.add_stored_struct_field,
                                          stamps=(self.ABI, self.STREAM)))

    def test_abi_pin_guard_refuses_a_removed_struct_field(self):
        result = self.judge(lambda repo: self.edit(
            repo, self.HEADER, '    uint64_t entry_incarnation;\n} pf_stream_order_action_t;',
            '} pf_stream_order_action_t;'))
        self.assert_refused(result, 'c-abi', self.ABI)
        self.assertIn('pf_stream_order_action_t: members changed', result[1])

    def test_abi_pin_guard_refuses_a_field_retyped_on_a_line_it_shares(self):
        result = self.judge(lambda repo: self.edit(
            repo, self.HEADER, '    uint32_t slippage_ticks, fee_kind; double fee_value;',
            '    uint32_t slippage_ticks; uint64_t fee_kind; double fee_value;'))
        self.assert_refused(result, 'c-abi', self.ABI)
        self.assertIn('pf_native_run_spec_v1: members changed', result[1])

    def test_abi_pin_guard_accepts_a_comment_edit_inside_a_struct(self):
        self.assert_passed(self.judge(lambda repo: self.edit(
            repo, self.HEADER, '    double  open;       /**< Open price.   */',
            '    double  open;       /**< Opening price of the bar. */')), changes={})

    # -- (B) the engine layout the stream stamp covers -------------------------------
    def test_abi_pin_guard_refuses_namespace_scope_pack_for_both_stamps(self):
        def pack_equity_point(repo):
            opening = "typedef struct pf_equity_point_s {\n"
            closing = "} pf_equity_point_t;\n"
            self.edit(repo, self.HEADER, opening, "#pragma pack(push, 1)\n" + opening)
            self.edit(repo, self.HEADER, closing, closing + "#pragma pack(pop)\n")

        for stamps in ((), (self.ABI, self.STREAM)):
            with self.subTest(stamps=stamps):
                outcome, log = self.judge(pack_equity_point, stamps=stamps)
                self.assertEqual(outcome, (1, 'failed', 1), log)
                for rule in ('c-abi', 'stream-layout'):
                    self.assertRegex(log, rf'(?m)^abi pin guard: FAIL {rule}: .*#pragma pack.*$')
                self.assertNotIn('FAIL stream-pins:', log)
                self.assertNotIn('abi pin guard: OK', log)

    def test_abi_pin_guard_ignores_pack_text_in_comments(self):
        self.assert_passed(self.judge(lambda repo: self.edit(
            repo, self.ENGINE, self.ENGINE_MEMBER,
            '    /*\n#pragma pack(push, 1)\n    */\n' + self.ENGINE_MEMBER)), changes={})

    def test_abi_pin_guard_refuses_changes_to_layout_declaration_forms(self):
        cases = (
            (self.ENGINE_MEMBER, '    alignas(32) double position_qty_ = 0.0;\n',
             'StrategyPosition'),
            ('enum class PositionSide { FLAT, LONG, SHORT };',
             'enum class PositionSide : unsigned char { FLAT, LONG, SHORT };', 'PositionSide'),
            ('class StrategyPosition {',
             'struct MeasuredLayoutBase { int value = 0; };\n'
             'class StrategyPosition : private MeasuredLayoutBase {', 'StrategyPosition'),
        )
        for old, new, name in cases:
            with self.subTest(declaration=new):
                result = self.judge(lambda repo: self.edit(repo, self.ENGINE, old, new))
                self.assert_refused(result, 'stream-layout', self.STREAM)
                self.assertRegex(result[1], r'(?m)^abi pin guard: stream-layout change: '
                                 rf'include/pineforge/engine\.hpp: (?:\w+::)*{name}: layout changed$')

    def test_abi_pin_guard_refuses_a_changed_bit_field_width(self):
        member = '    int64_t next_position_cycle_seq_'
        bit_field = member + ' : 48;\n'
        result = self.judge(
            lambda repo: self.edit(repo, self.ENGINE, bit_field, member + ' : 47;\n'),
            arrange=lambda repo: self.edit(repo, self.ENGINE, member + ' = 1;\n', bit_field))
        self.assert_refused(result, 'stream-layout', self.STREAM)
        self.assertRegex(result[1], r'(?m)^abi pin guard: stream-layout change: '
                         r'include/pineforge/engine\.hpp: (?:\w+::)*StrategyPosition: layout changed$')

    def test_abi_pin_guard_refuses_an_added_engine_member_without_the_stream_stamp(self):
        result = self.judge(self.add_engine_member)
        self.assert_refused(result, 'stream-layout', self.STREAM)
        self.assertRegex(result[1], r'(?m)^abi pin guard: stream-layout change: '
                                    r'include/pineforge/engine\.hpp: (\w+::)*StrategyPosition: '
                                    r'layout changed$')

    def test_abi_pin_guard_accepts_an_added_engine_member_with_a_higher_stream_stamp(self):
        self.assert_passed(self.judge(self.add_engine_member, stamps=(self.STREAM,)),
                           changes={'stream-layout': 1})

    def test_abi_pin_guard_refuses_a_removed_engine_member(self):
        result = self.judge(lambda repo: self.edit(
            repo, self.ENGINE, '    int64_t next_position_cycle_seq_ = 1;\n', ''))
        self.assert_refused(result, 'stream-layout', self.STREAM)
        self.assertIn('StrategyPosition: layout changed', result[1])

    def test_abi_pin_guard_refuses_an_engine_member_retyped_across_lines(self):
        old = '    detail::LotBook pyramid_entries_;  // individual entries for trade reporting\n'
        new = ('    std::vector<PyramidEntry,\n'
               '                std::allocator<PyramidEntry>>\n'
               '        pyramid_entries_;  // individual entries for trade reporting\n')
        result = self.judge(lambda repo: self.edit(repo, self.ENGINE, old, new))
        self.assert_refused(result, 'stream-layout', self.STREAM)
        self.assertIn('StrategyPosition: layout changed', result[1])

    def test_abi_pin_guard_refuses_an_added_virtual_function(self):
        old = '    virtual void on_native_run_begin() {}\n'
        result = self.judge(lambda repo: self.edit(
            repo, self.HOST, old, old + '    virtual void on_native_run_begin_shadow() {}\n'))
        self.assert_refused(result, 'stream-layout', self.STREAM)
        self.assertIn('NativeStrategyHost: layout changed', result[1])

    def test_abi_pin_guard_refuses_a_member_added_to_the_execution_consumer(self):
        old = '    bool run_warnings_unavailable_ = false;\n'
        result = self.judge(lambda repo: self.edit(
            repo, self.CONSUMER, old, old + '    bool run_warnings_shadow_ = false;\n'))
        self.assert_refused(result, 'stream-layout', self.STREAM)
        self.assertRegex(result[1], r'(?m)^abi pin guard: stream-layout change: '
                                    r'src/native_execution_consumer\.hpp: '
                                    r'(\w+::)*NativeExecutionConsumer: layout changed$')

    def test_abi_pin_guard_accepts_engine_edits_that_move_no_layout(self):
        def edits(repo):
            self.edit(repo, self.ENGINE, '    double net_profit() const { return net_profit_sum_; }',
                      '    double net_profit() const { return net_profit_sum_ + 0.0; }')
            self.edit(repo, self.HOST, '    virtual void guard_native_mutation(const char* operation);\n',
                      '    virtual void guard_native_mutation(const char* operation);\n'
                      '    bool guard_native_mutation_armed() const { return !stream_warmup_mode_; }\n'
                      '    static constexpr int kGuardWitness = 3;\n')
            self.edit(repo, self.ENGINE, self.ENGINE_MEMBER,
                      '    // The signed units the position holds.\n'
                      '    double\n        position_qty_  /* reflowed */\n        = 0.0;\n')
        self.assert_passed(self.judge(edits), changes={})

    def test_abi_pin_guard_accepts_a_change_of_the_host_and_adapter_probe_only(self):
        result = self.judge(lambda repo: self.edit(
            repo, self.PROBE,
            'sizeof(Adapter)', 'sizeof(Host)'))
        self.assert_passed(result, changes={})
        self.assertNotIn('tests/', result[1])

    def test_abi_pin_guard_accepts_a_member_added_to_the_adapter_host(self):
        old = '    PineExecutionAdapter adapter_;\n'
        result = self.judge(lambda repo: self.edit(
            repo, self.ADAPTER_HOST, old, old + '    int adapter_shadow_ = 0;\n'))
        self.assert_passed(result, changes={})
        self.assertNotIn('pine_strategy_host', result[1])

    def test_abi_pin_guard_accepts_a_change_outside_both_boundaries(self):
        self.assert_passed(self.judge(self.touch_readme), changes={})

    def test_abi_pin_guard_refuses_two_engine_members_swapped(self):
        # An offset move that leaves the class size alone.
        first = '    int64_t diag_input_bars_processed_ = 0;\n'
        second = '    int64_t diag_script_bars_processed_ = 0;\n'
        result = self.judge(lambda repo: self.edit(repo, self.ENGINE, first + second,
                                                   second + first))
        self.assert_refused(result, 'stream-layout', self.STREAM)
        self.assertIn('StrategyReport: layout changed', result[1])

    # -- (C) the measured pins of the stream layout ----------------------------------
    PIN_CHANGE = (r'(?m)^abi pin guard: stream-pins change: tests/stream_engine_layout_pins\.inc: '
                  r'{key}: {state}$')

    def test_abi_pin_guard_refuses_a_changed_offset_pin_without_the_stream_stamp(self):
        result = self.judge(lambda repo: self.repin(
            repo, 'PF_STREAM_LAYOUT_MEMBER(BacktestEngine, trades_, ', last=False))
        self.assert_refused(result, 'stream-pins', self.STREAM)
        found = re.search(self.PIN_CHANGE.format(
            key='BacktestEngine::trades_',
            state=r'offset ([0-9]+) size ([0-9]+) -> offset ([0-9]+) size ([0-9]+)'), result[1])
        self.assertIsNotNone(found, result[1])
        self.assertEqual((int(found[3]) - int(found[1]), found[4]), (8, found[2]))

    def test_abi_pin_guard_refuses_a_changed_class_size_pin_without_the_stream_stamp(self):
        result = self.judge(lambda repo: self.repin(
            repo, 'PF_STREAM_LAYOUT_SIZE(NativeExecutionConsumer, '))
        self.assert_refused(result, 'stream-pins', self.STREAM)
        found = re.search(self.PIN_CHANGE.format(
            key=r'sizeof\(NativeExecutionConsumer\)', state=r'size ([0-9]+) -> size ([0-9]+)'),
            result[1])
        self.assertIsNotNone(found, result[1])
        self.assertEqual(int(found[2]) - int(found[1]), 8)

    def test_abi_pin_guard_refuses_a_removed_pin_row(self):
        def remove(repo):
            row = self.pin_row(repo, 'PF_STREAM_LAYOUT_MEMBER(NativeExecutionConsumer, '
                                     'rows_current_, ')
            self.edit(repo, self.PINS, row + '\n', '')
        result = self.judge(remove)
        self.assert_refused(result, 'stream-pins', self.STREAM)
        self.assertRegex(result[1], self.PIN_CHANGE.format(
            key='NativeExecutionConsumer::rows_current_', state='removed'))

    def test_abi_pin_guard_refuses_an_added_pin_row(self):
        def add(repo):
            row = self.pin_row(repo, 'PF_STREAM_LAYOUT_MEMBER(BacktestEngine, trades_, ')
            self.edit(repo, self.PINS, row + '\n',
                      row + '\n' + row.replace('trades_, ', 'position_qty_, ') + '\n')
        result = self.judge(add)
        self.assert_refused(result, 'stream-pins', self.STREAM)
        self.assertRegex(result[1], self.PIN_CHANGE.format(
            key='BacktestEngine::position_qty_', state='added'))

    def test_abi_pin_guard_accepts_changed_pins_with_a_higher_stream_stamp(self):
        result = self.judge(lambda repo: self.repin(
            repo, 'PF_STREAM_LAYOUT_MEMBER(BacktestEngine, trades_, ', last=False),
            stamps=(self.STREAM,))
        self.assert_passed(result, changes={'stream-pins': 1})

    def test_abi_pin_guard_refuses_changed_pins_under_a_higher_abi_stamp(self):
        result = self.judge(lambda repo: self.repin(
            repo, 'PF_STREAM_LAYOUT_MEMBER(BacktestEngine, trades_, ', last=False),
            stamps=(self.ABI,))
        self.assert_refused(result, 'stream-pins', self.STREAM)

    def test_abi_pin_guard_refuses_pins_left_behind_by_a_raised_stream_stamp(self):
        raised = []
        outcome, log = self.judge(lambda repo: raised.append(
            self.move_stamp(repo, self.STREAM, pins=False)))
        self.assertEqual(outcome, (1, 'failed', 1), log)
        self.assertIn(
            f'abi pin guard: FAIL stream-pins: {self.PINS} carries stamp {raised[0] - 1}; '
            f'{self.HEADER} defines {self.STREAM} {raised[0]}: measure the layout for that '
            'stamp and pin it', log.splitlines())
        self.assertNotIn('abi pin guard: OK', log)

    def test_abi_pin_guard_refuses_an_engine_change_whose_pins_follow_it_without_the_stamp(self):
        def member_and_pins(repo):
            self.add_engine_member(repo)
            self.repin(repo, 'PF_STREAM_LAYOUT_MEMBER(BacktestEngine, trades_, ', last=False)
            self.repin(repo, 'PF_STREAM_LAYOUT_SIZE(BacktestEngine, ')
        with self.subTest(raised='nothing'):
            result = self.judge(member_and_pins)
            self.assert_refused(result, 'stream-layout', self.STREAM, also=('stream-pins',))
        with self.subTest(raised=self.ABI):
            result = self.judge(member_and_pins, stamps=(self.ABI,))
            self.assert_refused(result, 'stream-layout', self.STREAM, also=('stream-pins',))
        with self.subTest(raised=self.STREAM):
            self.assert_passed(self.judge(member_and_pins, stamps=(self.STREAM,)),
                               changes={'stream-layout': 1, 'stream-pins': 2})

    def test_abi_pin_guard_accepts_a_comment_edit_in_the_pins(self):
        def comment(repo):
            target = repo / self.PINS
            target.write_text('// A note that pins nothing.\n'
                              + target.read_text(encoding='utf-8'), encoding='utf-8')
        self.assert_passed(self.judge(comment), changes={})

    def test_abi_pin_guard_refuses_a_head_without_pins(self):
        outcome, log = self.judge(lambda repo: self.git(repo, 'rm', '-q', '--', self.PINS))
        self.assertEqual(outcome, self.NOT_COMPARED, log)
        self.assertIn(f'has no {self.PINS}', log)
        self.assertNotIn('abi pin guard: OK', log)

    def test_abi_pin_guard_refuses_pin_text_that_is_not_a_row(self):
        def malformed(repo):
            target = repo / self.PINS
            target.write_text(target.read_text(encoding='utf-8')
                              + 'PF_STREAM_LAYOUT_MEMBER(BacktestEngine, trades_)\n',
                              encoding='utf-8')
        outcome, log = self.judge(malformed, stamps=(self.STREAM,))
        self.assertEqual(outcome, self.NOT_COMPARED, log)
        self.assertIn('holds text that is not a pin row', log)

    def test_abi_pin_guard_accepts_new_pins_only_in_the_range_that_brings_the_check(self):
        checker = self.SCRIPTS[0]
        for without, expected in (((checker, self.PINS), None),
                                  ((self.PINS,), f'holds {checker} and no {self.PINS}')):
            with self.subTest(base_lacks=without):
                repo, seed = self.repository()
                self.git(repo, 'rm', '-q', '--', *without)
                base = self.commit(repo, 'A base from before the pins')
                self.git(repo, 'checkout', '-q', seed, '--', *without)
                head = self.commit(repo, 'The pins arrive')
                outcome, log = self.run_stage(repo, self.pull_request(repo, base, head))
                self.assertIn(f'range base={base} head={head} merge_base={base} ', log)
                if expected is None:
                    self.assert_passed((outcome, log), changes={})
                    self.assertRegex(log, r'(?m)^abi pin guard: stream-pins: \S+ base=[0-9]+ '
                                          r'head=[0-9]+; pin rows base=none head=[1-9][0-9]*; '
                                          r'changes=0$')
                    self.assertIn('this range introduces the pins', log)
                else:
                    self.assertEqual(outcome, self.NOT_COMPARED, log)
                    self.assertIn(expected, log)

    def test_abi_pin_guard_pins_hold_exactly_the_members_the_measured_row_names(self):
        # The measured comparison is the CTest row test_stream_engine_layout; this
        # holds its three files together where that row is not built.
        self.stage(ROOT)
        source = (ROOT / self.MEASURED).read_text(encoding='utf-8')
        listed = re.findall(r'^    X\((\w+), (\w+), \w+, ([.\w]*)\)(?: \\)?$', source, re.MULTILINE)
        inventory = [f'{kind}::{member}{path}' for kind, member, path in listed]
        self.assertEqual(len(inventory), len(set(inventory)), 'a member is listed twice')
        self.assertEqual(
            [sum(key.startswith(kind + '::') for key in inventory)
             for kind in ('BacktestEngine', 'NativeExecutionConsumer')], [31, 7])
        pins = (ROOT / self.PINS).read_text(encoding='utf-8')
        members = re.findall(r'^PF_STREAM_LAYOUT_MEMBER\((\w+), ([\w.]+), [0-9]+, [0-9]+\)$',
                             pins, re.MULTILINE)
        self.assertEqual(sorted(f'{kind}::{member}' for kind, member in members),
                         sorted(inventory))
        self.assertEqual(sorted(re.findall(r'^PF_STREAM_LAYOUT_SIZE\((\w+), [0-9]+\)$', pins,
                                           re.MULTILINE)),
                         ['BacktestEngine', 'NativeExecutionConsumer'])
        header = (ROOT / self.HEADER).read_text(encoding='utf-8')
        self.assertEqual(
            re.findall(r'^PF_STREAM_LAYOUT_STAMP\(([0-9]+)u\)$', pins, re.MULTILINE),
            re.findall(r'^#define ' + self.STREAM + r' ([0-9]+)u$', header, re.MULTILINE))
        lane = (ROOT / self.LANE).read_text(encoding='utf-8')
        self.assertEqual(lane.count(
            'if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")\n'
            '    list(APPEND TEST_SOURCES test_stream_engine_layout)\n'
            '    pineforge_add_unit_test(test_stream_engine_layout)\n'
            'endif()\n'), 1)

    def test_abi_pin_guard_reaches_the_engine_class_and_the_types_it_holds(self):
        repo, base = self.repository()
        self.touch_readme(repo)
        head = self.commit(repo)
        result = subprocess.run(
            [sys.executable, '-B', str(repo / 'scripts/check_abi_pin_guard.py'),
             '--base', base, '--head', head, '--list-covered'],
            cwd=repo, capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertRegex(result.stdout, r'(?m)^abi pin guard: stream-layout: .*; '
                                        r'files head=[1-9][0-9]* unreadable=0; changes=0$')
        covered = re.findall(r'^abi pin guard: covered: (\S+) \((\S+)\)$', result.stdout,
                             re.MULTILINE)
        names = {key.rsplit('::', 1)[-1] for key, _ in covered}
        self.assertGreater(len(covered), 20, result.stdout)
        self.assertLessEqual({'BacktestEngine', 'TradeLedger', 'SymInfo', 'Bar', 'PyramidEntry',
                              'TimeframeAggregator', 'RuntimeContextService',
                              'IExecutionConsumer', 'NativeExecutionConsumer'}, names)
        # expectation corrected: BacktestEngine in engine.hpp -> NativeStrategyHost in
        # native_host.hpp and StrategyPosition in engine.hpp, because the one class is
        # split: the host has a header of its own (native_host.hpp, `class NativeStrategyHost`),
        # and its fields stay in engine.hpp, in nine classes of which the position is the first.
        for name, header in (('NativeStrategyHost', self.HOST), ('StrategyPosition', self.ENGINE),
                             ('NativeExecutionConsumer', self.CONSUMER)):
            self.assertIn(header, {path for key, path in covered
                                   if key.rsplit('::', 1)[-1] == name}, name)
        self.assertNotIn('PineStrategyHost', names)
        self.assertNotIn('PineExecutionAdapter', names)
        for _, path in covered:
            self.assertFalse(path.startswith(('include/pineforge/source/', 'include/pineforge/compat/',
                                              'src/source/', 'src/compat/', 'tests/')), path)

    def test_abi_pin_guard_takes_another_guarded_type_as_one_more_rule_row(self):
        # Not a shipped rule: the row exists only in this case's copy of the
        # check. It shows that the range, the stamps and the verdict serve a
        # third rule unchanged; the shipped table keeps its two rows.
        self.stage(ROOT)
        import check_abi_pin_guard
        self.assertEqual([(rule.name, rule.stamp) for rule in check_abi_pin_guard.RULES],
                         [('c-abi', self.ABI), ('stream-layout', self.STREAM),
                          ('stream-pins', self.STREAM)])
        self.assertEqual(tuple(rule.name for rule in check_abi_pin_guard.RULES), self.RULES)
        shipped = '         layout_changes(STREAM_ROOTS, KERNEL_ROOTS, ADAPTER_ROOTS)),\n'
        row = ("    Rule('host-layout', STREAM_STAMP,\n"
               "         layout_changes((('PineStrategyHost', "
               "'include/pineforge/source/pine_strategy_host.hpp'),), KERNEL_ROOTS, ())),\n")
        old = '    PineExecutionAdapter adapter_;\n'
        for stamps, refused in (((), True), ((self.STREAM,), False)):
            with self.subTest(stamps=stamps):
                repo, base = self.repository()
                self.edit(repo, self.SCRIPTS[0], shipped, shipped + row)
                base = self.commit(repo, 'The fixture copy of the check gains a third row')
                self.edit(repo, self.ADAPTER_HOST, old, old + '    int adapter_shadow_ = 0;\n')
                for name in stamps:
                    self.move_stamp(repo, name)
                head = self.commit(repo)
                result = self.run_stage(repo, self.pull_request(repo, base, head))
                self.assertIn(f'range base={base} head={head} merge_base={base} ', result[1])
                self.assertRegex(result[1], r'(?m)^abi pin guard: host-layout: '
                                            r'PF_STREAM_ENGINE_LAYOUT_VERSION base=[0-9]+ '
                                            r'head=[0-9]+; .*; changes=1$')
                self.assertRegex(result[1], r'(?m)^abi pin guard: host-layout change: '
                                            r'include/pineforge/source/pine_strategy_host\.hpp: '
                                            r'(\w+::)*PineStrategyHost: layout changed$')
                if refused:
                    self.assert_refused(result, 'host-layout', self.STREAM)
                    self.assertNotIn('FAIL stream-layout', result[1])
                else:
                    self.assert_passed(result, changes={'host-layout': 1})

    # -- one stamp never answers for the other ---------------------------------------
    def test_abi_pin_guard_refuses_the_stream_stamp_raised_for_a_c_abi_change(self):
        self.assert_refused(self.judge(self.move_size_pin, stamps=(self.STREAM,)),
                            'c-abi', self.ABI)

    def test_abi_pin_guard_refuses_the_abi_stamp_raised_for_an_engine_layout_change(self):
        self.assert_refused(self.judge(self.add_engine_member, stamps=(self.ABI,)),
                            'stream-layout', self.STREAM)

    def test_abi_pin_guard_needs_both_stamps_for_a_change_of_both_layouts(self):
        both = (self.move_size_pin, self.add_engine_member)
        with self.subTest(raised='neither'):
            outcome, log = self.judge(*both)
            self.assertEqual(outcome, (1, 'failed', 1), log)
            self.assertIn('FAIL c-abi: ', log)
            self.assertIn('FAIL stream-layout: ', log)
        with self.subTest(raised=self.ABI):
            self.assert_refused(self.judge(*both, stamps=(self.ABI,)), 'stream-layout', self.STREAM)
        with self.subTest(raised=self.STREAM):
            self.assert_refused(self.judge(*both, stamps=(self.STREAM,)), 'c-abi', self.ABI)
        with self.subTest(raised='both'):
            self.assert_passed(self.judge(*both, stamps=(self.ABI, self.STREAM)),
                               changes={'c-abi': 2, 'stream-layout': 1})

    def test_abi_pin_guard_refuses_a_lowered_stamp(self):
        for name, rule in ((self.ABI, 'c-abi'), (self.STREAM, 'stream-layout')):
            with self.subTest(stamp=name):
                lowered = []
                outcome, log = self.judge(
                    lambda repo: lowered.append(self.move_stamp(repo, name, by=-1)))
                self.assertEqual(outcome, (1, 'failed', 1), log)
                self.assertIn(f'abi pin guard: FAIL {rule}: {name} fell from {lowered[0] + 1} '
                              f'to {lowered[0]}; a stamp never decreases', log.splitlines())

    def test_abi_pin_guard_lets_a_stamp_that_no_release_has_carried_go_back(self):
        guard, change = sys.modules[ci_preflight.NotCompared.__module__], ['a member removed']
        self.assertEqual(guard.owed(self.STREAM, 'stream-layout', change, 38, 37, None), [])
        for name, base, head in ((self.STREAM, 38, 36), (self.STREAM, 37, 36), (self.STREAM, 39, 37), (self.ABI, 38, 37)):
            with self.subTest(stamp=name, base=base, head=head):
                self.assertEqual(guard.owed(name, 'rule', change, base, head, None),
                                 [f'FAIL rule: {name} fell from {base} to {head}; a stamp never decreases'])

    def test_abi_pin_guard_accepts_stamps_raised_without_a_layout_change(self):
        self.assert_passed(self.judge(stamps=(self.ABI, self.STREAM)), changes={})

    def test_abi_pin_guard_refuses_a_stamp_value_the_base_tip_already_holds(self):
        repo, base = self.repository()
        self.move_size_pin(repo)
        taken = self.move_stamp(repo, self.ABI)
        tip = self.commit(repo, 'Main moves a pin and raises the stamp')
        self.git(repo, 'checkout', '-q', '-b', 'topic', base)
        self.edit(repo, self.RUNTIME, self.WIDE_PIN, self.WIDE_PIN.replace('== 16', '== 24'))
        self.assertEqual(self.move_stamp(repo, self.ABI), taken)
        head = self.commit(repo, 'A branch from the older base moves another pin')
        outcome, log = self.run_stage(repo, self.pull_request(repo, tip, head))
        self.assertEqual(outcome, (1, 'failed', 1), log)
        self.assertIn(f'abi pin guard: range base={tip} head={head} merge_base={base} ', log)
        self.assertRegex(log, rf"(?m)^abi pin guard: FAIL c-abi: [1-9][0-9]* layout change\(s\) need "
                              rf"{self.ABI} raised above {taken}, the value at the base's tip; "
                              rf"it is {taken}$")

    # -- the range comes from the run, and a missing one never passes ----------------
    def test_abi_pin_guard_refuses_an_event_payload_it_cannot_read(self):
        repo, base = self.repository()
        self.move_size_pin(repo)
        self.commit(repo)
        outcome, log = self.run_stage(repo, {
            'GITHUB_EVENT_NAME': 'pull_request_target',
            'GITHUB_EVENT_PATH': str(repo.parent / 'absent-event.json')})
        self.assertEqual(outcome, self.NOT_COMPARED, log)
        self.assertIn('NOT COMPARED: the pull_request_target event payload cannot be read', log)

    def test_abi_pin_guard_refuses_an_event_head_that_is_not_checked_out(self):
        repo, base = self.repository()
        self.touch_readme(repo)
        named = self.commit(repo)
        self.move_size_pin(repo)
        self.commit(repo, 'A later commit the event does not name')
        outcome, log = self.run_stage(repo, self.pull_request(repo, base, named))
        self.assertEqual(outcome, self.NOT_COMPARED, log)
        self.assertIn('is not the checked-out commit', log)

    def test_abi_pin_guard_refuses_an_event_base_the_repository_lacks(self):
        repo, _ = self.repository()
        self.move_size_pin(repo)
        head = self.commit(repo)
        outcome, log = self.run_stage(repo, self.pull_request(repo, '12ab' * 10, head))
        self.assertEqual(outcome, self.NOT_COMPARED, log)
        self.assertIn('is not a commit in this repository', log)

    def test_abi_pin_guard_refuses_a_pull_request_range_with_no_commit(self):
        repo, base = self.repository()
        outcome, log = self.run_stage(repo, self.pull_request(repo, base, base))
        self.assertEqual(outcome, self.NOT_COMPARED, log)
        self.assertIn('holds no commit', log)

    def test_abi_pin_guard_refuses_a_stamp_with_more_than_one_definition(self):
        def redefined_in_the_runtime(repo):
            target = repo / self.RUNTIME
            target.write_text('#undef PF_ABI_VERSION\n#define PF_ABI_VERSION 9\n'
                              + target.read_text(encoding='utf-8'), encoding='utf-8')

        def defined_twice_in_the_header(repo):
            target = repo / self.HEADER
            target.write_text(target.read_text(encoding='utf-8')
                              + '#define PF_STREAM_ENGINE_LAYOUT_VERSION 9u\n', encoding='utf-8')

        for change, said in ((redefined_in_the_runtime, 'src/c_abi.cpp defines or undefines '
                              'PF_ABI_VERSION'),
                             (defined_twice_in_the_header, 'PF_STREAM_ENGINE_LAYOUT_VERSION 2 times')):
            with self.subTest(change=change.__name__):
                repo, base = self.repository()
                change(repo)
                self.move_size_pin(repo)
                self.move_stamp(repo, self.ABI)
                head = self.commit(repo)
                outcome, log = self.run_stage(repo, self.pull_request(repo, base, head))
                self.assertEqual(outcome, self.NOT_COMPARED, log)
                self.assertIn(said, log)
                self.assertNotIn('abi pin guard: OK', log)

    def test_abi_pin_guard_judges_the_range_of_a_push_event(self):
        repo, base = self.repository()
        self.move_size_pin(repo)
        head = self.commit(repo)
        path = repo.parent / 'push.json'
        path.write_text(json.dumps({'before': base, 'after': head}))
        outcome, log = self.run_stage(repo, {'GITHUB_EVENT_NAME': 'push',
                                             'GITHUB_EVENT_PATH': str(path)})
        self.assert_refused((outcome, log), 'c-abi', self.ABI)
        self.assertIn(f'range base={base} head={head} merge_base={base} ', log)
        self.assertIn('from=push event', log)

    def test_abi_pin_guard_judges_the_base_a_build_host_is_given(self):
        repo, base = self.repository()
        self.add_engine_member(repo)
        head = self.commit(repo)
        self.git(repo, 'checkout', '-q', '--detach')
        self.git(repo, 'branch', '-q', '-D', 'main')
        self.git(repo, 'update-ref', '-d', 'refs/remotes/origin/main')
        outcome, log = self.run_stage(repo, {'PINEFORGE_DOC_REVERT_BASE': base})
        self.assert_refused((outcome, log), 'stream-layout', self.STREAM)
        self.assertIn(f'range base={base} head={head} merge_base={base} ', log)
        self.assertIn('from=PINEFORGE_DOC_REVERT_BASE', log)

    def test_abi_pin_guard_judges_the_merge_base_with_main_outside_an_event(self):
        repo, base = self.repository()
        self.git(repo, 'checkout', '-q', '-b', 'topic')
        self.add_struct_field(repo)
        head = self.commit(repo)
        outcome, log = self.run_stage(repo, {})
        self.assert_refused((outcome, log), 'c-abi', self.ABI)
        self.assertIn(f'range base={base} head={head} merge_base={base} ', log)
        self.assertIn('from=merge base with refs/remotes/origin/main', log)

    def test_abi_pin_guard_is_skipped_not_passed_at_the_tip_of_main_outside_an_event(self):
        repo, base = self.repository()
        outcome, log = self.run_stage(repo, {})
        self.assertEqual(outcome, (0, 'skipped', 77), log)
        self.assertIn('NOT COMPARED: HEAD is the tip of main; its commits were judged before the merge',
                      log.splitlines())
        self.assertIn(f'abi pin guard: NOT COMPARED: {base} is contained in its base', log)
        self.assertNotIn('abi pin guard: OK', log)

    def test_abi_pin_guard_refuses_a_run_with_no_event_no_base_and_no_main_ref(self):
        repo, _ = self.repository()
        self.move_size_pin(repo)
        self.commit(repo)
        self.git(repo, 'checkout', '-q', '--detach')
        self.git(repo, 'branch', '-q', '-D', 'main')
        self.git(repo, 'update-ref', '-d', 'refs/remotes/origin/main')
        outcome, log = self.run_stage(repo, {})
        self.assertEqual(outcome, self.NOT_COMPARED, log)
        self.assertIn('the range cannot be established', log)


if __name__ == '__main__':
    if any(arg == '--slice' or arg.startswith('--slice=') for arg in sys.argv[1:]):
        parser = argparse.ArgumentParser(description=__doc__)
        parser.add_argument('--slice', required=True, metavar='I/8')
        args = parser.parse_args()
        try:
            program = unittest.main(argv=[sys.argv[0]],
                                    testLoader=PreflightSliceLoader(args.slice), exit=False)
        except ValueError as error:
            parser.error(str(error))
        if program.result.testsRun == 0:
            parser.exit(1, f'slice {args.slice} ran no tests\n')
        sys.exit(not program.result.wasSuccessful())
    else:
        unittest.main()
