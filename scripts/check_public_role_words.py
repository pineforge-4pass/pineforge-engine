#!/usr/bin/env python3
"""Keep internal working names out of public text.

The bare numbered design stages in docs/design/native-feature-parity.md
describe engine stages and are deliberately absent from the expression.
Check role words in PUBLIC_PATHS and machine names in scripts/, tracked
files only. Text must be valid UTF-8; NUL-containing assets are also
searched, using reversible byte decoding.
Exit 0 for a clean scope, 1 for findings or any listing or reading failure.
"""
from __future__ import annotations

import argparse
from functools import lru_cache
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parent.parent
# Retain the two previously cleaned files while covering all public roots.
PUBLIC_PATHS = (
    'docs/',
    'README.md',
    'CHANGELOG.md',
    'src/',
    'include/',
    'scripts/arena_bound.py',
    'tests/test_arena_bound.py',
)

# The original alternatives keep their boundaries. The added alternatives
# preserve substring matching, except for the two-digit integration names.
ROLE_WORD_RE = re.compile(
    # The name of a time zone (Asia/...) may stand in a public file.
    r'(?<!Asia/)(?:'
    r'\b(?:[A-Z]+-TOP|[A-Z0-9]+-CX|CR-[0-9]{3}|LB-[0-9]+|'
    r'rj-20[0-9]{6}[a-z0-9]*(?:-[a-z0-9]+)*|CX-\w+-\w+)\b|'
    r'R[0-9]+ lane|PERF-D[0-9]+|\bINT[0-9]{2}\b|TRIAGE[0-9]+|AUDIT[0-9]+|'
    r'supervisor call|owner call|lane brief|OWNER DECISION|Taipei'
    r')'
)

SCRIPT_WORD_RE = re.compile(r'[a-z0-9]+')
MACHINE_NAME_SHA256 = (
    '92f473809e5979a7da2b7f52771b3a9e3d7105dcb0f24ae333c5bf279b863d73',
    'db88950fe98569668fa8dbbf604d6c8dc77785c57987de4ddf36cdf3ee31a9aa',
    '2de2a32d6fe8f588139f503673d6f951204993186cf2f9af5701408452a2f46c',
    '70db5b445d896d08969ff1890c02f459faee35fce094ff233239ecdde9dc1a03',
)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--root', type=Path, default=ROOT)
    root = parser.parse_args(argv).root.resolve()
    try:
        listed = subprocess.run(
            ['git', '-C', str(root), 'ls-files', '-z', '--', *PUBLIC_PATHS, 'scripts/'],
            capture_output=True,
        )
    except OSError as error:
        print(f'check_public_role_words: git ls-files failed: {error}', file=sys.stderr)
        return 1
    if listed.returncode:
        reason = listed.stderr.decode('utf-8', errors='replace').strip()
        print('check_public_role_words: git ls-files failed: '
              + (reason or f'exit {listed.returncode}'), file=sys.stderr)
        return 1
    paths = sorted({os.fsdecode(path) for path in listed.stdout.split(b'\0') if path})
    if not paths:
        print('check_public_role_words: no tracked files in the public scope',
              file=sys.stderr)
        return 1

    @lru_cache(maxsize=None)
    def machine_name(word: str) -> bool:
        return hashlib.sha256(word.encode('ascii')).hexdigest() in MACHINE_NAME_SHA256

    hits = 0
    role_files = script_files = 0
    read_failed = False
    for path in paths:
        try:
            data = (root / path).read_bytes()
        except OSError as error:
            print(f'{path}: cannot read tracked file: {error}', file=sys.stderr)
            read_failed = True
            continue
        try:
            body = data.decode('latin-1' if b'\0' in data else 'utf-8')
        except UnicodeDecodeError as error:
            print(f'{path}: cannot decode tracked text as UTF-8: {error}', file=sys.stderr)
            read_failed = True
            continue
        script = path.startswith('scripts/')
        check_roles = not script or path in PUBLIC_PATHS
        role_files += check_roles
        script_files += script
        for line_number, line in enumerate(body.splitlines(), 1):
            if check_roles:
                for match in ROLE_WORD_RE.finditer(line):
                    print(f'{path}:{line_number}: {match.group(0)}')
                    hits += 1
            if script and any(machine_name(word) for word in SCRIPT_WORD_RE.findall(line.lower())):
                print(f'{path}:{line_number}: internal machine name')
                hits += 1

    if hits:
        print('say it in plain public words; see docs/ci.md')
    if hits or read_failed:
        return 1
    print(f'check_public_role_words: no internal names found '
          f'({role_files} tracked files checked for role words; '
          f'{script_files} tracked files checked for machine names)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
