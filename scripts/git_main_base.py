"""Find the commit a branch is compared from: its merge base with main."""
from __future__ import annotations

from collections.abc import Iterator
import os
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parent.parent
MAX_COMMITS = 400
MAIN_TIP_NOTICE = 'NOT COMPARED: HEAD is the tip of main; its commits were judged before the merge'

# The subject GitHub gives the commit a pull request merges as on main.
MERGED_PULL_REQUEST = re.compile(r' \(#\d+\)$')


class GitError(Exception):
    """git could not answer; exit status 2."""


def git(*args: str, root: Path = ROOT, check: bool = True) -> str:
    result = subprocess.run(['git', '-C', str(root), *args], capture_output=True, text=True)
    if check and result.returncode:
        raise GitError('git ' + ' '.join(args) + ': ' + result.stderr.strip())
    return result.stdout if result.returncode == 0 else ''


def resolve(ref: str, root: Path) -> str:
    out = git('rev-parse', '--verify', '--quiet', ref + '^{commit}', root=root, check=False).strip()
    if not out:
        raise GitError(f'cannot resolve {ref!r}')
    return out


def main_tips(root: Path) -> Iterator[str]:
    for ref in ('refs/remotes/origin/main', 'refs/heads/main'):
        tip = git('rev-parse', '--verify', '--quiet', ref + '^{commit}', root=root,
                  check=False).strip()
        if tip:
            yield tip


def default_base(root: Path) -> str | None:
    env = os.environ.get('PINEFORGE_DOC_REVERT_BASE')
    if env:
        return resolve(env, root)
    for tip in main_tips(root):
        base = git('merge-base', 'HEAD', tip, root=root, check=False).strip()
        if base:
            return base
    return merged_pull_request(root)


def merged_pull_request(root: Path) -> str | None:
    """With no branch ref, the newest first-parent ancestor of HEAD a pull request
    merged as (subject `... (#N)`), HEAD itself included: the merge base with main."""
    log = git('log', '--first-parent', f'--max-count={MAX_COMMITS}', '--format=%H %s', 'HEAD',
              root=root, check=False)
    for line in log.splitlines():
        sha, _, subject = line.partition(' ')
        if MERGED_PULL_REQUEST.search(subject):
            return sha
    return None
