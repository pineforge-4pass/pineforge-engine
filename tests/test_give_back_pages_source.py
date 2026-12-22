#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""A call that gives mapped pages back to the system stands in one file, or in none.

Mapped pages go back only through give_back_pages in mapped_pages.hpp.
"""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parent.parent
FOLDERS = ("include", "src", "runner", "docker")
OWNERS = {
    "MADV_DONTNEED": "include/pineforge/detail/mapped_pages.hpp",
    "MADV_FREE": None,
    "MADV_REMOVE": None,
}


def main():
    places, read = {word: [] for word in OWNERS}, 0
    for folder in FOLDERS:
        for path in sorted((ROOT / folder).rglob("*")):
            # Python keeps a compiled copy of a source, with its words, in __pycache__.
            if path.is_file() and "__pycache__" not in path.parts:
                read += 1
                for number, line in enumerate(path.read_bytes().splitlines(), 1):
                    for word in OWNERS:
                        if word.encode() in line:
                            places[word].append((path.relative_to(ROOT).as_posix(), number))
    wrong = []
    for word, owner in OWNERS.items():
        wrong += [f"{name}:{number}: {word} may stand {f'only in {owner}' if owner else 'nowhere'}"
                  for name, number in places[word] if name != owner]
        if owner and owner not in dict(places[word]):
            wrong.append(f"{owner}: {word} is missing")
    if wrong:
        print("\n".join(wrong), file=sys.stderr)
        return 1
    print(f"PASS {read} files read, {', '.join(OWNERS)} only where they may stand")
    return 0


if __name__ == "__main__":
    sys.exit(main())
