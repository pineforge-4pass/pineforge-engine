#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""No trade leans on `long double`, so it is the same on every machine.

The type has 64 bits on x86 Linux, 113 on ARM Linux and only those of a double on a Mac.
"""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parent.parent
FOLDERS = ("include", "src")
# It counts memory in that type, and no trade reads the count.
ALLOWED = ("src/matrix.cpp",)
COMMENT = re.compile(r"//[^\n]*|/\*.*?\*/", re.DOTALL)
# The type by its name, and a number written in it, such as 10.L or 0x1p63L.
WIDE = re.compile(r"\blong\s+double\b|(?:\d\.\d*|(?<=[\d.])[eEpP][+-]?\d+)[lL]\b")


def main():
    read, wrong = 0, []
    for folder in FOLDERS:
        for path in sorted((ROOT / folder).rglob("*")):
            name = path.relative_to(ROOT).as_posix()
            if not path.is_file() or name in ALLOWED:
                continue
            read += 1
            code = COMMENT.sub(lambda comment: "\n" * comment[0].count("\n"),
                               path.read_text(encoding="utf-8", errors="replace"))
            wrong += [f"{name}:{number}: {line.strip()}"
                      for number, line in enumerate(code.splitlines(), 1) if WIDE.search(line)]
    if wrong or not read:
        print("\n".join(wrong) or "NOT COMPARED: no source file was read", file=sys.stderr)
        return 1
    print(f"PASS {read} files read, none takes a number wider than a double")
    return 0


if __name__ == "__main__":
    sys.exit(main())
