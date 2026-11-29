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
* Baseline promotion verifies its downloaded cloud-sql-proxy binary with
  `sha256sum -c` against the pinned digest before making it executable or
  running it.
* The documentation workflows (`docs.yml` and `docs-post.yml`) verify their
  downloaded doxygen 1.13.2 tarball with `sha256sum -c` against the pinned
  digest before unpacking or using it.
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
DOCS_WORKFLOW = 'docs.yml'
DOCS_POST_WORKFLOW = 'docs-post.yml'
CLOUD_SQL_PROXY_URL = (
    'https://storage.googleapis.com/cloud-sql-connectors/cloud-sql-proxy/'
    'v2.14.1/cloud-sql-proxy.linux.amd64'
)
CLOUD_SQL_PROXY_SHA256 = (
    'e48115261929445f468ae7ae86be199781bafda56837c9f33644892df8d46997'
)
DOXYGEN_URL = (
    'https://github.com/doxygen/doxygen/releases/download/'
    'Release_1_13_2/doxygen-1.13.2.linux.bin.tar.gz'
)
DOXYGEN_SHA256 = (
    'f2c0a349403bc5b5ade3f501301e32b49ea31b3182666954bc398452fbc0dd1c'
)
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
_CLOUD_SQL_PROXY_DOWNLOAD = re.compile(
    r'(?<![\w./-])(?:curl|wget)\b.*\bcloud-sql-proxy\b')
_DOXYGEN_DOWNLOAD = re.compile(
    r'(?<![\w./-])(?:curl|wget)\b.*\bdoxygen\b')
_DOWNLOAD_OUT = re.compile(
    r'''(?:^|\s)(?:-[A-Za-z]*o|--output|-O|--output-document)(?:\s+|=)(['"]?)([^'"\s]+)\1''')
_SHA256SUM_CHECK = re.compile(
    r'(?<![\w./-])sha256sum\b(?:[^|;&]*\s)(?:-[A-Za-z]*c|--check)(?![\w-])')
_HEX64 = re.compile(r'(?<![0-9a-fA-F])[0-9a-fA-F]{64}(?![0-9a-fA-F])')
_CHMOD_OR_INSTALL = re.compile(r'(?<![\w./-])(?:chmod|install)\b')
_PROXY_EXEC = re.compile(r'''^['"]?[\w/.-]*cloud-sql-proxy['"]?(?:\s|$)''')
_UNPACK_OR_USE_ARCHIVE = re.compile(
    r'(?<![\w./-])(?:tar|bsdtar|gtar|gzip|gunzip|zcat|chmod|install|ln)\b')
_DOXYGEN_EXEC = re.compile(r'''^['"]?[\w/.-]*doxygen['"]?(?:\s|$)''')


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


def step_env(step: list[str]) -> dict[str, str]:
    """A step's literal env entries as name -> unquoted value."""
    env: dict[str, str] = {}
    for line in step_keys(step).get('env', []):
        if not _is_code(line):
            continue
        match = re.match(
            r'''^\s*([A-Za-z_][A-Za-z0-9_]*)\s*:\s*'''
            r'''(?:'([^']*)'|"([^"]*)"|([^#\s][^#]*?))\s*(?:#.*)?$''',
            line,
        )
        if not match:
            continue
        value = (
            match.group(2) if match.group(2) is not None
            else match.group(3) if match.group(3) is not None
            else match.group(4).strip()
        )
        env[match.group(1)] = value
    return env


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


def _normalize_shell_path(path: str) -> str:
    return re.sub(r'\$\{([A-Za-z_][A-Za-z0-9_]*)\}', r'$\1', path)


def _uses_downloaded_proxy(command: str, target: str) -> bool:
    if _CHMOD_OR_INSTALL.search(command) or _PROXY_EXEC.search(command):
        return True
    normalized = _normalize_shell_path(command)
    return re.match(rf'''^['"]?{re.escape(target)}['"]?(?:\s|$)''', normalized) is not None


def _checks_pinned_digest(
    command: str,
    target: str,
    expected_sha256: str = CLOUD_SQL_PROXY_SHA256,
) -> bool:
    if (not _SHA256SUM_CHECK.search(command)
            or '||' in command
            or re.match(r'^if\b', command) is not None):
        return False
    if _HEX64.findall(command) != [expected_sha256]:
        return False
    normalized = _normalize_shell_path(command)
    return re.search(rf'''(?:^|[\s'"]){re.escape(target)}(?:$|[\s'"])''', normalized) is not None


def cloud_sql_proxy_download_steps(text: str) -> list[tuple[str, str, list[str]]]:
    """Every step that downloads cloud-sql-proxy: its job, name and commands."""
    found = []
    for job, body in jobs(text).items():
        for step in steps(body):
            commands = run_commands(step)
            if any(_CLOUD_SQL_PROXY_DOWNLOAD.search(command) for command in commands):
                name = step_keys(step).get('name', [''])[0].split('#')[0].strip()
                found.append((job, name, commands))
    return found


def cloud_sql_proxy_digest_findings(text: str) -> list[str]:
    """cloud-sql-proxy downloads without a pinned sha256sum -c check before chmod/use."""
    findings = []
    for job, name, commands in cloud_sql_proxy_download_steps(text):
        for index, command in enumerate(commands):
            if not _CLOUD_SQL_PROXY_DOWNLOAD.search(command):
                continue
            if CLOUD_SQL_PROXY_URL not in command:
                findings.append(
                    f'job {job} ({name}): download URL does not match pinned cloud-sql-proxy URL')
                continue
            target_match = _DOWNLOAD_OUT.search(command)
            if not target_match:
                findings.append(
                    f'job {job} ({name}): cloud-sql-proxy download writes to no target path')
                continue
            target = _normalize_shell_path(target_match.group(2))
            tail = commands[index + 1:]
            first_use = next(
                (offset for offset, follower in enumerate(tail)
                 if _uses_downloaded_proxy(follower, target)),
                len(tail))
            if not any(_checks_pinned_digest(follower, target)
                       for follower in tail[:first_use]):
                findings.append(
                    f'job {job} ({name}): cloud-sql-proxy download has no sha256sum -c check '
                    f'against the pinned digest before chmod or execution')
    return findings


def _expand_step_env(command: str, env: dict[str, str]) -> str:
    def replace(match: re.Match[str]) -> str:
        name = match.group(1) or match.group(2)
        return env.get(name, match.group(0))
    return re.sub(
        r'\$\{([A-Za-z_][A-Za-z0-9_]*)\}|\$([A-Za-z_][A-Za-z0-9_]*)',
        replace,
        command,
    )


def _uses_downloaded_doxygen(command: str, target: str) -> bool:
    if _UNPACK_OR_USE_ARCHIVE.search(command) or _DOXYGEN_EXEC.search(command):
        return True
    normalized = _normalize_shell_path(command)
    return re.match(rf'''^['"]?{re.escape(target)}['"]?(?:\s|$)''', normalized) is not None


def doxygen_download_steps(text: str) -> list[tuple[str, str, dict[str, str], list[str]]]:
    """Every step that downloads doxygen: its job, name, env and commands."""
    found = []
    for job, body in jobs(text).items():
        for step in steps(body):
            commands = run_commands(step)
            if any(_DOXYGEN_DOWNLOAD.search(command) for command in commands):
                name = step_keys(step).get('name', [''])[0].split('#')[0].strip()
                found.append((job, name, step_env(step), commands))
    return found


def doxygen_digest_findings(text: str) -> list[str]:
    """doxygen downloads without a pinned sha256sum -c check before unpack or use."""
    findings = []
    for job, name, env, commands in doxygen_download_steps(text):
        for index, command in enumerate(commands):
            if not _DOXYGEN_DOWNLOAD.search(command):
                continue
            if DOXYGEN_URL not in _expand_step_env(command, env):
                findings.append(
                    f'job {job} ({name}): download URL does not match pinned doxygen 1.13.2 URL')
                continue
            if '|' in command:
                findings.append(
                    f'job {job} ({name}): doxygen download pipes to another command '
                    f'without a sha256sum -c check against the pinned digest')
                continue
            target_match = _DOWNLOAD_OUT.search(command)
            if not target_match:
                findings.append(
                    f'job {job} ({name}): doxygen download writes to no target path')
                continue
            target = _normalize_shell_path(target_match.group(2))
            tail = commands[index + 1:]
            first_use = next(
                (offset for offset, follower in enumerate(tail)
                 if _uses_downloaded_doxygen(follower, target)),
                len(tail))
            if not any(_checks_pinned_digest(follower, target, DOXYGEN_SHA256)
                       for follower in tail[:first_use]):
                findings.append(
                    f'job {job} ({name}): doxygen download has no sha256sum -c check '
                    f'against the pinned digest before unpack or use')
    return findings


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


class CloudSqlProxyDigest(unittest.TestCase):
    """promote-baseline.yml: cloud-sql-proxy is verified against its pinned sha256."""

    def test_promotion_cloud_sql_proxy_download_checks_pinned_sha256(self) -> None:
        text = (WORKFLOWS / PROMOTION).read_text(encoding='utf-8')
        population = [(job, name) for job, name, _ in cloud_sql_proxy_download_steps(text)]
        self.assertEqual(population, [('promote', 'Start cloud-sql-proxy')])
        self.assertEqual(cloud_sql_proxy_digest_findings(text), [])

    def test_cloud_sql_proxy_digest_rule_decides_each_synthetic_shape(self) -> None:
        def workflow(body: str) -> str:
            return ('name: synthetic\n'
                    'on: push\n'
                    'permissions: {}\n'
                    'jobs:\n'
                    '  promote:\n'
                    '    runs-on: ubuntu-24.04\n'
                    '    steps:\n'
                    '      - name: Start cloud-sql-proxy\n'
                    '        run: |\n'
                    '          set -euo pipefail\n'
                    f'{body}')

        download = (
            '          proxy_tmp=$(mktemp "${RUNNER_TEMP:-/tmp}/cloud-sql-proxy.XXXXXX")\n'
            '          curl -fsSLo "$proxy_tmp" \\\n'
            f'            {CLOUD_SQL_PROXY_URL}\n'
        )
        wrong_digest = '0' * 64
        pinned = f'          echo "{CLOUD_SQL_PROXY_SHA256}  ${{proxy_tmp}}" | sha256sum -c -\n'
        wrong = f'          echo "{wrong_digest}  ${{proxy_tmp}}" | sha256sum -c -\n'
        variable = '          echo "${PROXY_SHA256}  ${proxy_tmp}" | sha256sum -c -\n'
        other_path = f'          echo "{CLOUD_SQL_PROXY_SHA256}  /tmp/other" | sha256sum -c -\n'
        masked = f'          echo "{CLOUD_SQL_PROXY_SHA256}  ${{proxy_tmp}}" | sha256sum -c - || true\n'
        activate = (
            '          chmod +x "$proxy_tmp"\n'
            '          mv -f "$proxy_tmp" /tmp/cloud-sql-proxy\n'
            '          /tmp/cloud-sql-proxy --port 5433 instance &\n'
        )
        for name, body, expected_findings in (
                ('pinned sha256 before chmod', download + pinned + activate, 0),
                ('no sha256 check', download + activate, 1),
                ('wrong sha256 digest', download + wrong + activate, 1),
                ('variable digest instead of literal', download + variable + activate, 1),
                ('sha256 check after chmod', download + activate + pinned, 1),
                ('sha256 check on different path', download + other_path + activate, 1),
                ('sha256 check failure masked', download + masked + activate, 1)):
            with self.subTest(shape=name):
                text = workflow(body)
                self.assertEqual(len(cloud_sql_proxy_download_steps(text)), 1)
                self.assertEqual(len(cloud_sql_proxy_digest_findings(text)), expected_findings)


class DoxygenDigest(unittest.TestCase):
    """docs.yml and docs-post.yml: doxygen 1.13.2 is verified against its pinned sha256."""

    def _assert_workflow_checks_doxygen_sha256(self, workflow_name: str) -> None:
        text = (WORKFLOWS / workflow_name).read_text(encoding='utf-8')
        population = [(job, name) for job, name, _, _ in doxygen_download_steps(text)]
        self.assertEqual(population, [('build', 'Install doxygen 1.13 + graphviz')])
        self.assertEqual(doxygen_digest_findings(text), [])

    def test_docs_workflow_doxygen_download_checks_pinned_sha256(self) -> None:
        self._assert_workflow_checks_doxygen_sha256(DOCS_WORKFLOW)

    def test_docs_post_workflow_doxygen_download_checks_pinned_sha256(self) -> None:
        self._assert_workflow_checks_doxygen_sha256(DOCS_POST_WORKFLOW)

    def test_doxygen_digest_rule_decides_each_synthetic_shape(self) -> None:
        def workflow(body: str, version: str = '1.13.2') -> str:
            return ('name: synthetic\n'
                    'on: push\n'
                    'permissions: {}\n'
                    'jobs:\n'
                    '  build:\n'
                    '    runs-on: ubuntu-24.04\n'
                    '    steps:\n'
                    '      - name: Install doxygen 1.13 + graphviz\n'
                    '        env:\n'
                    f'          DOXYGEN_VERSION: "{version}"\n'
                    '        run: |\n'
                    '          set -euo pipefail\n'
                    f'{body}')

        url = (
            '"https://github.com/doxygen/doxygen/releases/download/'
            'Release_1_13_2/doxygen-${DOXYGEN_VERSION}.linux.bin.tar.gz"'
        )
        download = (
            '          doxygen_tmp=$(mktemp "${RUNNER_TEMP:-/tmp}/doxygen.XXXXXX")\n'
            '          curl -fsSLo "$doxygen_tmp" \\\n'
            f'            {url}\n'
        )
        piped = (
            f'          curl -sSL {url} \\\n'
            '            | sudo tar -xz -C /opt\n'
        )
        wrong_digest = '0' * 64
        pinned = f'          echo "{DOXYGEN_SHA256}  ${{doxygen_tmp}}" | sha256sum -c -\n'
        wrong = f'          echo "{wrong_digest}  ${{doxygen_tmp}}" | sha256sum -c -\n'
        variable = '          echo "${DOXYGEN_SHA256}  ${doxygen_tmp}" | sha256sum -c -\n'
        other_path = f'          echo "{DOXYGEN_SHA256}  /tmp/other" | sha256sum -c -\n'
        masked = f'          echo "{DOXYGEN_SHA256}  ${{doxygen_tmp}}" | sha256sum -c - || true\n'
        unpack = (
            '          sudo tar -xzf "$doxygen_tmp" -C /opt\n'
            '          rm -f "$doxygen_tmp"\n'
            '          sudo ln -sf "/opt/doxygen-${DOXYGEN_VERSION}/bin/doxygen" /usr/local/bin/doxygen\n'
            '          doxygen --version\n'
        )
        for name, text, expected_findings in (
                ('pinned sha256 before unpack', workflow(download + pinned + unpack), 0),
                ('piped directly to tar', workflow(piped), 1),
                ('no sha256 check', workflow(download + unpack), 1),
                ('wrong sha256 digest', workflow(download + wrong + unpack), 1),
                ('variable digest instead of literal', workflow(download + variable + unpack), 1),
                ('sha256 check after unpack', workflow(download + unpack + pinned), 1),
                ('sha256 check on different path', workflow(download + other_path + unpack), 1),
                ('sha256 check failure masked', workflow(download + masked + unpack), 1),
                ('wrong doxygen version in env',
                 workflow(download + pinned + unpack, version='1.14.0'), 1)):
            with self.subTest(shape=name):
                self.assertEqual(len(doxygen_download_steps(text)), 1)
                self.assertEqual(len(doxygen_digest_findings(text)), expected_findings)


if __name__ == '__main__':
    unittest.main()
