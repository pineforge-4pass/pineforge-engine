#!/usr/bin/env python3
"""Supply-chain rules for .github/workflows, read from the workflow files.

A ci_preflight stage (workflow-supply-chain-tests) runs this module. It reads
the files as text with the standard library alone. The workflows keep to block
YAML with jobs at two spaces and steps at six, which is all the reader below
understands; the population row fails when the reader stops seeing a known
install, so a workflow it cannot read never passes by silence.

The rules:

* Baseline promotion grants nothing at the workflow level. The block there
  names one scope, the OIDC token, as none, which leaves every scope it does
  not name at none as well. Each job of promote-baseline.yml declares its own
  token scopes, and the OIDC grant is on the promote job alone.
* An npm or pip install runs no package install script in a job that already
  holds a credential: the step comes before every step that leaves a
  credential behind, or the install switches the scripts off (npm
  --ignore-scripts; pip wheels only, with hashes).

A step leaves a credential behind when later steps of its job can reach it: a
checkout that keeps the job token, an action that hands out a token or cloud
credential, or a registry login. A secret in one step's own env stays in that
step and is not counted.
"""
from __future__ import annotations

from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
WORKFLOWS = ROOT / '.github' / 'workflows'
PROMOTION = 'promote-baseline.yml'
# Actions whose result is a credential the rest of the job can use.
CREDENTIAL_ACTIONS = (
    'actions/create-github-app-token',
    'tibdex/github-app-token',
    'google-github-actions/auth',
    'aws-actions/configure-aws-credentials',
    'azure/login',
    'docker/login-action',
)
_JOB = re.compile(r'^  ([A-Za-z0-9_-]+):\s*(?:#.*)?$')
_STEP_KEY = re.compile(r'^(?:      - |        )([A-Za-z0-9_-]+)\s*:\s?(.*)$')
_NODE_INSTALL = re.compile(
    r'(?<![\w./-])(?:npm\s+(?:ci|install|i|add)|yarn(?:\s+(?:install|add))?'
    r'|pnpm\s+(?:install|i|add)|npx|npm\s+exec|pnpm\s+dlx|yarn\s+dlx)(?![\w-])')
_PIP_INSTALL = re.compile(r'(?<![\w./-])(?:pip3?|python3?\s+-m\s+pip)\s+install(?![\w-])')
_DOCKER_LOGIN = re.compile(r'(?<![\w-])docker\s+login(?![\w-])')


def _indent(line: str) -> int:
    return len(line) - len(line.lstrip(' '))


def _is_code(line: str) -> bool:
    """Neither blank nor a comment-only line."""
    return bool(line.strip()) and not line.lstrip().startswith('#')


def top_level_block(text: str, key: str) -> list[str] | None:
    """One top-level key: its own line and every deeper line, comments out.

    None when the workflow has no such key."""
    lines = text.splitlines()
    for index, line in enumerate(lines):
        if re.match(rf'{re.escape(key)}\s*:', line):
            block = [line]
            for follower in lines[index + 1:]:
                if _is_code(follower) and _indent(follower) == 0:
                    break
                block.append(follower)
            return [entry.rstrip() for entry in block if _is_code(entry)]
    return None


def jobs(text: str) -> dict[str, list[str]]:
    """Each job's lines by job name, in file order, the header line excluded."""
    lines = text.splitlines()
    found: dict[str, list[str]] = {}
    current = None
    inside = False
    for line in lines:
        if not inside:
            inside = re.match(r'jobs\s*:\s*(?:#.*)?$', line) is not None
            continue
        if _is_code(line) and _indent(line) == 0:
            break
        header = _JOB.match(line)
        if header:
            current = header.group(1)
            found[current] = []
        elif current is not None:
            found[current].append(line)
    return found


def job_permissions(job_lines: list[str]) -> list[str] | None:
    """A job's own grants, one 'scope: level' each; None when it declares none."""
    for index, line in enumerate(job_lines):
        match = re.match(r'^    permissions\s*:\s*(.*)$', line)
        if not match:
            continue
        inline = match.group(1).split('#')[0].strip()
        if inline:
            return [inline]
        block = []
        for follower in job_lines[index + 1:]:
            if not _is_code(follower):
                continue
            if _indent(follower) <= 4:
                break
            block.append(' '.join(follower.split()))
        return block
    return None


def steps(job_lines: list[str]) -> list[list[str]]:
    """The steps of one job, each as its lines; none for a job without steps."""
    found: list[list[str]] = []
    inside = False
    for line in job_lines:
        if not inside:
            inside = re.match(r'^    steps\s*:\s*(?:#.*)?$', line) is not None
            continue
        if line.startswith('      - '):
            found.append([line])
        elif _is_code(line) and _indent(line) <= 4:
            break
        elif found:
            found[-1].append(line)
    return found


def step_keys(step: list[str]) -> dict[str, list[str]]:
    """A step's own keys: the inline value first, then the deeper lines."""
    keys: dict[str, list[str]] = {}
    current = None
    for line in step:
        match = _STEP_KEY.match(line)
        if match:
            current = match.group(1)
            keys[current] = [match.group(2)]
        elif current is not None:
            keys[current].append(line)
    return keys


def run_commands(step: list[str]) -> list[str]:
    """The step's shell text as logical lines: comments out, continuations joined."""
    lines = [line.strip() for line in step_keys(step).get('run', []) if _is_code(line)]
    text = re.sub(r'\\\n', ' ', '\n'.join(lines))
    return [' '.join(line.split()) for line in text.splitlines() if line.strip()]


def leaves_a_credential(step: list[str]) -> str | None:
    """Why later steps of the job can reach a credential after this step."""
    keys = step_keys(step)
    action = keys.get('uses', [''])[0].split('#')[0].strip().split('@')[0]
    if action == 'actions/checkout':
        inputs = [line.split('#')[0].strip() for line in keys.get('with', [])]
        kept = not any(re.fullmatch(r'''persist-credentials\s*:\s*['"]?false['"]?''', entry)
                       for entry in inputs)
        if kept:
            return 'a checkout that keeps the job token'
    if action in CREDENTIAL_ACTIONS:
        return f'{action}'
    if any(_DOCKER_LOGIN.search(command) for command in run_commands(step)):
        return 'a registry login'
    return None


def runs_no_install_script(command: str) -> bool:
    """Whether an install command cannot run code shipped by a package."""
    if _NODE_INSTALL.search(command):
        return re.search(r'(?<![\w-])--ignore-scripts(?![\w-])', command) is not None
    return (re.search(r'''--only-binary[= ]\s*['"]?:all:['"]?''', command) is not None
            and re.search(r'(?<![\w-])--require-hashes(?![\w-])', command) is not None)


def install_rows(text: str) -> list[tuple[str, str, str | None]]:
    """Every npm or pip install of one workflow: its job, its command and the
    credential the job already holds when the step starts (None for none)."""
    rows = []
    for job, body in jobs(text).items():
        credential = None
        for step in steps(body):
            for command in run_commands(step):
                if _NODE_INSTALL.search(command) or _PIP_INSTALL.search(command):
                    rows.append((job, command, credential))
            credential = credential or leaves_a_credential(step)
    return rows


def install_script_exposures(text: str) -> list[str]:
    """The installs that can run a package's code while a credential exists."""
    return [f'job {job}: `{command}` runs after {credential}'
            for job, command, credential in install_rows(text)
            if credential is not None and not runs_no_install_script(command)]


def workflow_texts() -> dict[str, str]:
    return {path.name: path.read_text(encoding='utf-8')
            for path in sorted(WORKFLOWS.glob('*.yml'))}


class PromotionTokenScope(unittest.TestCase):
    """promote-baseline.yml: the token scopes sit on the jobs that use them."""

    def setUp(self) -> None:
        self.text = (WORKFLOWS / PROMOTION).read_text(encoding='utf-8')

    def test_promotion_grants_no_token_scope_at_the_workflow_level(self) -> None:
        # A workflow-level grant reaches every job that declares none of its
        # own, including a job added later. The block stays in block form and
        # names the OIDC scope: scripts/ci_preflight.py reads it for a job that
        # declares no scopes, and refuses a pinned job that would inherit a
        # block naming that scope at any level.
        self.assertEqual(top_level_block(self.text, 'permissions'),
                         ['permissions:', '  id-token: none'])

    def test_promotion_oidc_grant_is_on_the_promote_job_alone(self) -> None:
        grants = {name: job_permissions(body) for name, body in jobs(self.text).items()}
        self.assertEqual(grants, {
            'promote-guard': ['contents: read', 'pull-requests: read'],
            'promote': ['contents: read', 'pull-requests: read', 'statuses: read',
                        'checks: read', 'id-token: write'],
        })


class InstallScripts(unittest.TestCase):
    """npm and pip installs against the credentials their jobs hold."""

    def test_package_installs_run_no_install_script_once_a_credential_exists(self) -> None:
        texts = workflow_texts()
        # The population first: a reader that sees no install passes nothing.
        # A new npm or pip install in a workflow is added here with its job.
        population = sorted((name, job, 'npm' if _NODE_INSTALL.search(command) else 'pip')
                            for name, text in texts.items()
                            for job, command, _ in install_rows(text))
        self.assertEqual(population, [
            ('native-live.yml', 'native-live', 'pip'),
            ('native-live.yml', 'native-live-shards', 'pip'),
            (PROMOTION, 'promote', 'npm'),
        ])
        exposures = [f'{name}: {exposure}' for name, text in texts.items()
                     for exposure in install_script_exposures(text)]
        self.assertEqual(exposures, [])

    def test_credential_rule_decides_each_synthetic_shape(self) -> None:
        def workflow(checkout_inputs: str, install: str, before: str = '') -> str:
            return ('name: synthetic\n'
                    'on: push\n'
                    'permissions: {}\n'
                    'jobs:\n'
                    '  work:\n'
                    '    runs-on: ubuntu-24.04\n'
                    '    steps:\n'
                    f'{before}'
                    '      - uses: actions/checkout@0000000000000000000000000000000000000000 # v0\n'
                    f'{checkout_inputs}'
                    '      # A comment between two steps.\n'
                    '      - name: Install\n'
                    '        run: |\n'
                    '          set -euo pipefail\n'
                    '          # npm ci in a comment is not a command\n'
                    f'{install}')

        kept = ''
        unkept = '        with:\n          persist-credentials: false\n'
        npm = '          npm ci --prefix tool\n'
        npm_off = '          npm ci --ignore-scripts --prefix tool\n'
        pip = '          python3 -m pip install -r requirements.txt\n'
        pip_off = ('          python3 -m pip install --no-input \\\n'
                   "            --require-hashes --only-binary ':all:' -r requirements.txt\n")
        mint = ('      - uses: actions/create-github-app-token@0000000000000000000000000000000000000000 # v0\n'
                '        with:\n          app-id: 1\n')
        login = ('      - name: Log in\n'
                 '        run: printf x | docker login registry.example --password-stdin\n')
        for name, text, exposed in (
                ('npm after a kept token', workflow(kept, npm), 1),
                ('npm without scripts after a kept token', workflow(kept, npm_off), 0),
                ('npm with no credential', workflow(unkept, npm), 0),
                ('npm after a minted token', workflow(unkept, npm, before=mint), 1),
                ('npm after a registry login', workflow(unkept, npm, before=login), 1),
                ('pip after a kept token', workflow(kept, pip), 1),
                ('pip wheels with hashes after a kept token', workflow(kept, pip_off), 0),
                ('pip with no credential', workflow(unkept, pip), 0)):
            with self.subTest(shape=name):
                self.assertEqual(len(install_rows(text)), 1)
                self.assertEqual(len(install_script_exposures(text)), exposed)


if __name__ == '__main__':
    unittest.main()
