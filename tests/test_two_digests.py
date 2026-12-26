# SPDX-License-Identifier: Apache-2.0
"""Two digests that go on together are those of Python's hashlib, with the SHA instructions and without them.

usage: test_two_digests.py PROGRAM...
"""
import hashlib
from pathlib import Path
import random
import subprocess
import sys
import tempfile

if __name__ == "__main__":
    dice = random.Random(20261227)
    data = dice.randbytes(300_000)
    cases, expected = [], []
    for _ in range(3_000):
        parts = []
        for _ in range(2):
            size = dice.randrange(dice.choice((2, 130, 5_000, 200_000)))
            parts.append((dice.randrange(len(data) - size), size))
        steps = [dice.randrange(dice.choice((3, 200, 70_000))) for _ in range(2 * dice.randrange(6))]
        cases.append(" ".join(map(str, (*parts[0], *parts[1], *steps))))
        expected.append(" ".join(hashlib.sha256(data[at:at + size]).hexdigest() for at, size in parts))
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        path = Path(directory) / "data"
        path.write_bytes(data)
        for program in sys.argv[1:]:
            got = subprocess.run([program, path], input="\n".join(cases) + "\n", capture_output=True, text=True,
                                 check=True).stdout.splitlines()
            assert len(got) == len(cases), f"NOT COMPARED: {program} gave {len(got)} lines for {len(cases)} cases"
            for case, told, right in zip(cases, got, expected):
                assert told == right, f"{program}: the parts and the calls {case}: expected {right}, got {told}"
