# SPDX-License-Identifier: Apache-2.0
"""The program that a user gets holds the name of no variable or option that only tests give.

usage: test_shipped_switches.py PROGRAM TEST_PROGRAM NAME...
"""
from pathlib import Path
import re
import sys

NAME = re.compile(rb"(?:PF_BATCH|PINEFORGE_LIVE_TEST)_[A-Z_]+|--test-[a-z-]+")


def names(program):
    return sorted({name.decode() for name in NAME.findall(Path(program).read_bytes())})


if __name__ == "__main__":
    shipped, test, *switches = sys.argv[1:]
    assert names(test) == sorted(switches), f"NOT COMPARED: {test} holds {names(test)}"
    assert names(shipped) == [], f"{shipped} holds {names(shipped)}"
