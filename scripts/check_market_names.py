#!/usr/bin/env python3
"""Refuse code that knows a market by its name or by its hours.

The settings of a run tell the time zone and the trading hours of its market. A
rule that asks for ``"America/New_York"`` holds for that market alone, and the
same bars of any other one get other answers.

Reads the C and C++, Python, JavaScript and TypeScript files under the named
directories (``include`` and ``src``), of this tree or of another one
(``--root``). Exits 1 with ``file:line`` diagnostics for

* a string that is the time zone of a place, such as ``"America/New_York"``. The
  table of their names, ``src/timezone_names.hpp``, may have them;
* a string that is trading hours, such as ``"0930-1600"``;
* an hour of the day in minutes, such as ``4 * 60``. In Python and the scripts it
  is one where something is compared with it: there such a product is mostly a
  wait in seconds;
* a comparison with 570 or 960, the opening and the close of a share in New York;

for more or fewer of them than ``KNOWN`` has, and for directories without such a
file, because the check then read the wrong ones. Exits 0 otherwise. A comment
passes, and so does a message that gives a place or its hours as an example
between other words. A plain number that got a name first, as in ``opens = 570``,
is not seen.
"""
from __future__ import annotations

import argparse
from pathlib import Path
import re
import sys
from typing import Sequence

ROOT = Path(__file__).resolve().parent.parent
DIRECTORIES = ('include', 'src')
TABLE = 'src/timezone_names.hpp'
# What still knows a market, and how often it stands in the file. Nothing joins this list, and what goes leaves it.
KNOWN = {
    # Where nobody told the hours of early and late trading (`extended_hours`) of a share in New York, bars beside its
    # regular hours show by these that the chart has such trading. The run names them (`symbol_facts_by_default`).
    ('src/source/pine_strategy_host.cpp', '"America/New_York"'): 2,
    ('src/source/pine_strategy_host.cpp', '"0930-1600"'): 2,
    ('src/source/pine_strategy_host.cpp', '"0400-2000"'): 2,
    # By the same hours go session.ispremarket and session.ispostmarket, on every market.
    ('src/session_time.cpp', '4 * 60'): 1,
    ('src/session_time.cpp', '20 * 60'): 1,
    # The hours of no market: the digits of a real text are put in their place.
    ('src/native_calendar.cpp', '"0000-0001"'): 1,
}
# The strings and the comments of a file. A quote behind a digit parts the digits of a number in C++.
_C = re.compile(r'R"(?P<mark>[^()\\\s"]{0,16})\((?P<raw>.*?)\)(?P=mark)"|"(?P<text>(?:\\.|[^"\\\n])*)"'
                r"|(?<![0-9A-Fa-f])'(?:\\.|[^'\\\n])*'|//[^\n]*|/\*.*?\*/", re.S)
_SCRIPT = re.compile(r'"(?P<text>(?:\\.|[^"\\\n])*)"' r"|'(?P<single>(?:\\.|[^'\\\n])*)'"
                     r'|`(?P<tick>(?:\\.|[^`\\])*)`|//[^\n]*|/\*.*?\*/', re.S)
_PYTHON = re.compile(r'"""(?P<long>.*?)"""' r"|'''(?P<other>.*?)'''" r'|"(?P<text>(?:\\.|[^"\\\n])*)"'
                     r"|'(?P<single>(?:\\.|[^'\\\n])*)'|#[^\n]*", re.S)
_ZONE = re.compile(r'(?:Africa|America|Antarctica|Arctic|Asia|Atlantic|Australia|Brazil|Canada|Chile|Europe|Indian'
                   r'|Mexico|Pacific|US)/[\w+/-]+')
_HOURS = re.compile(r'\d{4}-\d{4}(?:[,A-Z]\d{4}(?:-\d{4})?)*(?::\d+)?')
_HOUR = r'(?:[1-9]|1\d|2[0-3])'
_PRODUCT = rf'{_HOUR} ?\* ?60|60 ?\* ?{_HOUR}'
_COMPARES = r'(?:[<>]=?|[=!]==?)'
# Not a part of another number or of a longer product, such as 4 * 60 * 1000.
_ALONE, _ENDS = r"(?<![\w.'])(?<!\* )", r"(?!\s*\*|[\w.'])"


def _compared(minutes: str) -> str:
    """A comparison with one of these. A shift, an arrow and a template's bracket are none."""
    return (rf'(?<![<>=-]){_COMPARES}\s+(?P<behind>{minutes}){_ENDS}'
            rf'|{_ALONE}(?P<ahead>{minutes})\s+{_COMPARES}\s')


_C_CLOCK = re.compile(rf'{_ALONE}(?P<product>{_PRODUCT}){_ENDS}|' + _compared('570|960'))
_CLOCK = re.compile(_compared(rf'{_PRODUCT}|570|960'))
# By kind of file: its strings and comments, and what an hour of the day looks like in it.
KINDS = {**dict.fromkeys(('.h', '.hpp', '.c', '.cpp', '.inc'), (_C, _C_CLOCK)),
         **dict.fromkeys(('.js', '.jsx', '.mjs', '.ts', '.tsx'), (_SCRIPT, _CLOCK)), '.py': (_PYTHON, _CLOCK)}


def _spaces(match: re.Match) -> str:
    return re.sub(r'[^\n]', ' ', match[0])


def places(name: str, text: str) -> dict[tuple[str, str], list[int]]:
    """The lines of a file on which it knows a market, by the words there and by what they are."""
    strings, clock = KINDS[Path(name).suffix]
    found: dict[tuple[str, str], list[int]] = {}

    def note(words: str, what: str, at: int) -> None:
        found.setdefault((words, what), []).append(text.count('\n', 0, at) + 1)

    for match in strings.finditer(text):
        words = match[match.lastgroup] if match.lastgroup else ''
        if _ZONE.fullmatch(words) and name != TABLE:
            note(f'"{words}"', 'is the time zone of a place', match.start())
        elif _HOURS.fullmatch(words):
            note(f'"{words}"', 'is the hours of a market', match.start())
    for match in clock.finditer(strings.sub(_spaces, text)):
        note(match[match.lastgroup], 'is an hour of the day', match.start(match.lastgroup))
    return found


def findings(root: Path, directories: Sequence[str] = DIRECTORIES) -> list[str]:
    """Every finding as "path:line: words"."""
    files = [path for directory in directories for path in sorted((root / directory).rglob('*'))
             if path.suffix in KINDS and path.is_file()]
    if not files:
        return [f'{root}: no code under {", ".join(directories)}']
    found = []
    for path in files:
        name = path.relative_to(root).as_posix()
        known = {words: count for (file, words), count in KNOWN.items() if file == name}
        for (words, what), lines in places(name, path.read_text(encoding='utf-8', errors='replace')).items():
            allowed = known.pop(words, 0)
            if len(lines) > allowed:
                found += [f'{name}:{line}: {words} {what}. The settings of a run tell it, for every market alike'
                          + (f' (known here: {allowed} of {len(lines)})' if allowed else '') for line in lines]
            elif len(lines) < allowed:
                known[words] = allowed
        found += [f'{name}: {words} no longer stands there {count} times: correct KNOWN in {Path(__file__).name}'
                  for words, count in known.items()]
    return found


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--root', type=Path, default=ROOT, help='the tree to read')
    parser.add_argument('directories', nargs='*', default=DIRECTORIES,
                        help='directories of the tree (include and src)')
    args = parser.parse_args(argv)
    found = findings(args.root.resolve(), args.directories)
    for line in found:
        print(line, file=sys.stderr)
    if not found:
        print('market names: no code but the known places knows a market by its name or its hours')
    return 1 if found else 0


if __name__ == '__main__':
    raise SystemExit(main())
