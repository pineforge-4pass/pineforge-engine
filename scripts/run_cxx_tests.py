#!/usr/bin/env python3
"""Runs the C++ tests of a build folder.

    python3 scripts/run_cxx_tests.py --build build [--jobs 4]

A row of the test list belongs to them if its command is a program that the folder has
built. scripts/build_prebuilt_bookworm.sh, with `tested` as its last word, runs them with
the very libraries that it packs. The other rows are scripts, and they ask for a checkout
and for tools that the release's image doesn't have. A program that hands over to pytest
is left out where there is no pytest, and that is said.
"""
import argparse
import importlib.util
import json
import subprocess
import sys
from pathlib import Path

NEEDS_PYTEST = {'test_quota_ledger'}


def program(command: list[str]) -> Path:
    """The program that a row starts, behind the variables that `cmake -E env` sets."""
    if command[1:3] == ['-E', 'env']:
        command = [word for word in command[3:] if '=' not in word]
    return Path(command[0]).resolve()


def main() -> int:
    ask = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ask.add_argument('--build', type=Path, required=True)
    ask.add_argument('--jobs', type=int, default=4)
    options = ask.parse_args()
    build = options.build.resolve()
    ctest = ['ctest', '--test-dir', str(build)]
    listed = subprocess.run([*ctest, '--show-only=json-v1'], check=True, stdout=subprocess.PIPE).stdout
    tests = json.loads(listed)['tests']
    left_out = NEEDS_PYTEST if importlib.util.find_spec('pytest') is None else set()
    numbers = []
    for number, test in enumerate(tests, 1):
        if not test.get('command') or build not in program(test['command']).parents:
            continue
        if test['name'] in left_out:
            print(f'{test["name"]} is left out: it needs pytest, and there is none here')
        else:
            numbers.append(number)
    if not numbers:
        sys.exit(f'{build}: no test in it is a C++ program')
    print(f'{len(numbers)} of {len(tests)} tests run, those that are C++ programs', flush=True)
    # ctest -I reads start, end, stride and then single numbers.
    first, *rest = numbers
    chosen = build / 'cxx-tests.txt'
    chosen.write_text(','.join(map(str, (first, first, 1, *rest))) + '\n', encoding='ascii')
    return subprocess.run([*ctest, '-I', str(chosen), '--parallel', str(options.jobs), '--timeout', '0',
                           '--output-on-failure']).returncode


if __name__ == '__main__':
    sys.exit(main())
