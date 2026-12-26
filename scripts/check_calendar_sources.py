#!/usr/bin/env python3
"""Count how often each function works out a trading day for itself.

For which date does a moment count? When does that day open, and when is it over?
Does it trade, and which day comes next? These questions are to have one answer, in
one file. Until then every function that looks into the trading hours, into what the
run is told of single dates, into the list of all trading days, into the days on file
or at a zone's clock has an answer of its own. scripts/calendar_sources.txt names each
of them and says how often it looks. This gate is red when

  * a function looks and isn't in the list, or it looks more often than the list says;
  * a function of the list is gone or looks less often: take its line out, or write the
    smaller number.

So the list can only get shorter. `--print` writes it as it stands now.

It reads the text of the program and is no compiler. Functions of one name in one file
count together, and what stands in no function counts for its file.
"""
from __future__ import annotations

import argparse
import re
import sys
from collections import Counter
from collections.abc import Iterator
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FOLDERS = ("include", "src")
SUFFIXES = (".cpp", ".hpp", ".h")
LIST = "scripts/calendar_sources.txt"
# The files with the one answer look everywhere and are left out by their names.
THE_ANSWER: tuple[str, ...] = ("src/trading_day.cpp", "src/trading_day.hpp", "src/trading_day_of_row.cpp",
                               "src/bar_of_date.cpp")

CALLS = (
    # the windows of the hours, and the dates on which they open
    "windows", "start_minutes", "end_minutes", "extended_start_minutes", "extended_end_minutes", "origin_minutes",
    "start_day_offset", "day_mask", "trading_days", "on_day",
    # the list of all trading days, and the days on file
    "dated_session", "stamp_index",
    # the clock of a zone
    "decompose_ms_local", "calendar_clock_ms", "wall_minute_ms", "session_wall_minute_ms", "resolve_civil_minutes",
    "floor_div_day", "local_offset_until",
)
MEMBERS = ("session_corrections", "session_holidays")  # what the run is told of single dates
LOOK = re.compile(rf"\b(?:(?:{'|'.join(CALLS)})\s*\(|(?:{'|'.join(MEMBERS)})\b)")

NO_CODE = re.compile(
    r'//[^\n]*|/\*.*?\*/|\bR"([^\s(]*)\(.*?\)\1"|"(?:\\.|[^"\\\n])*"|' r"(?<!\w)'(?:\\.|[^'\\\n])*'", re.DOTALL)
DIRECTIVE = re.compile(r"^[ \t]*#(?:\\\n|[^\n])*", re.MULTILINE)
# What stands ahead of a class or a function and has parts that look like one.
AHEAD = re.compile(r"\btemplate\s*<(?:[^<>]|<(?:[^<>]|<[^<>]*>)*>)*>|\[\[[^\]]*\]\]|\b(?:public|private|protected)\s*:")
NAMESPACE = re.compile(r"\bnamespace\b[^;()]*$|\bextern\s*$")
CLASS = re.compile(r"\b(?:class|struct|union)\s+(?:alignas\s*\([^)]*\)\s*)?([\w:]+)")
AFTER_ARGUMENTS = re.compile(r"\)(?:\s|const|noexcept|override|final|&|->[^;{}]*)*$")
MEMBER_LIST = re.compile(r"\)[\s\w]*:(?!:)")  # where a constructor begins to set its members
FUNCTION = re.compile(
    r"((?:~?\w+(?:<[^<>;{}]*>)?\s*::\s*)*(?:operator\s*(?:\(\s*\)|[^\s\w(]+|\w[\w\s:<>*&]*)|~?[A-Za-z_]\w*))\s*\(")
# What can stand in front of a parenthesis and names no function.
OTHER_WORDS = frozenset(
    "if for while switch catch return sizeof alignof alignas decltype noexcept static_assert defined throw new delete "
    "void bool char short int long float double unsigned signed auto const".split())

PARTS = {
    "for good": "What reads the hours' text, asks the clock, or only takes, hands on and compares what is told.",
    "until it is turned": "What answers one of these questions for itself.",
}
NO_FUNCTION = "(no function)"
Place = tuple[str, str]  # a file, and a function in it

HELP = f"""
A trading day has one date, one opening and one end, whoever asks. So take the answer
from a function that has it already, and don't look for it once more. If this change
has made a function better, write what is left of it into {LIST}
(`python3 scripts/check_calendar_sources.py --print` shows the whole list as it is now)."""


def begins(head: str) -> tuple[bool, str]:
    """Whether the brace behind this text opens a scope, and the name of the scope or of the function."""
    head = AHEAD.sub(" ", head)
    if NAMESPACE.search(head):
        return True, ""
    classes = CLASS.findall(head)
    if classes and not AFTER_ARGUMENTS.search(head):
        return True, classes[-1]
    for found in FUNCTION.finditer(head):
        name = re.sub(r"\s+", "", found.group(1)).replace("operator", "operator ").strip()
        inside_a_value = head[:found.start()].rstrip().endswith(("=", ",", "(", ":")) and "::" not in name
        if name not in OTHER_WORDS and not inside_a_value:
            return False, name
    return False, ""


def functions_of(text: str) -> Iterator[Place]:
    """Each piece of code that works something out: the function that it is of, if any, and the code."""
    code = DIRECTIVE.sub(" ", NO_CODE.sub(" ", text))
    scopes: list[str] = []
    name, begin, depth, head, inside = "", 0, 0, 0, 0
    for sign in re.finditer(r"[{};]", code):
        at, step = sign.start(), {"{": 1, "}": -1, ";": 0}[sign.group()]
        if depth:
            depth += step
            if not depth:
                yield name, code[begin:at]
                head, begin = at + 1, 0
            continue
        # A value in parentheses, such as that of an argument that can be left out, ends no head.
        if inside or (step == 1 and code.count("(", head, at) > code.count(")", head, at)):
            begin = begin or at + 1
            inside += step
            continue
        before = code[head:at].strip()
        if step == 1:
            depth = 1
            if before.startswith(","):  # behind a member that a constructor sets with braces the constructor goes on
                begin = head
                continue
            if before:
                is_scope, name = begins(before)
                if is_scope:
                    scopes.append(name)
                    head, begin, depth = at + 1, 0, 0
                    continue
                if name:
                    name = "::".join([scope for scope in scopes if scope] + [name])
            members = MEMBER_LIST.search(code, head, at)
            begin = members.end() if members else begin or at + 1
            continue
        yield "", before.partition("=")[2]
        if step and scopes:
            scopes.pop()
        head, begin = at + 1, 0


def looks_in(root: Path) -> Counter[Place]:
    """How often each function of the program looks."""
    found: Counter[Place] = Counter()
    for folder in FOLDERS:
        for path in sorted((root / folder).rglob("*")):
            file = path.relative_to(root).as_posix()
            if path.suffix not in SUFFIXES or file in THE_ANSWER:
                continue
            for name, code in functions_of(path.read_text(encoding="utf-8")):
                looks = len(LOOK.findall(code))
                if looks:
                    found[file, name or NO_FUNCTION] += looks
    return found


def read_list(text: str) -> dict[str, dict[Place, int]]:
    """The two parts of the list: a file, a function and a number in each row."""
    parts: dict[str, dict[Place, int]] = {part: {} for part in PARTS}
    part = ""
    for row in text.splitlines():
        row = row.split("#", 1)[0].strip()
        if row.startswith("["):
            part = row.strip("[]")
        elif row:
            file, rest = row.split(None, 1)
            name, looks = rest.rsplit(None, 1)
            parts[part][file, name] = int(looks)
    return parts


def compare(found: Counter[Place], listed: dict[Place, int]) -> list[str]:
    problems = []
    for place in sorted(found.keys() | listed.keys()):
        now, then = found.get(place, 0), listed.get(place, 0)
        file, name = place
        if not then:
            problems.append(f"{file}: {name} looks {now} times for itself and isn't in {LIST}")
        elif not now:
            problems.append(f"{file}: {name} is gone or doesn't look any more: take its line out of {LIST}")
        elif now > then:
            problems.append(f"{file}: {name} looks {now} times for itself, and {LIST} says {then}")
        elif now < then:
            problems.append(f"{file}: {name} looks only {now} times: write {now} for {then} into {LIST}")
    return problems


def write_list(found: Counter[Place], parts: dict[str, dict[Place, int]]) -> str:
    """The list for these looks. A function that is new in it waits with those that are to be turned."""
    for_good = parts["for good"].keys()
    rows = ["# The functions that work out a trading day for themselves, and how often each one looks into the",
            "# hours, the lists of dates, the days on file or at the clock (scripts/check_calendar_sources.py).",
            "# This list only gets shorter."]
    for part, what in PARTS.items():
        rows += ["", f"[{part}]", f"# {what}"]
        rows += [f"{file} {name} {looks}" for (file, name), looks in sorted(found.items())
                 if ((file, name) in for_good) == (part == "for good")]
    return "\n".join(rows) + "\n"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", type=Path, default=ROOT)
    parser.add_argument("--print", action="store_true", dest="whole", help="print the list as it stands now")
    options = parser.parse_args(argv)
    found = looks_in(options.root)
    path = options.root / LIST
    parts = read_list(path.read_text(encoding="utf-8") if path.exists() else "")
    if options.whole:
        print(write_list(found, parts), end="")
        return 0
    problems = compare(found, {place: looks for part in parts.values() for place, looks in part.items()})
    for problem in problems:
        print(problem, file=sys.stderr)
    if problems:
        print(HELP, file=sys.stderr)
    waiting = parts["until it is turned"]
    print(f"calendar sources: {len(waiting)} functions with {sum(waiting.values())} looks are still to be turned, "
          f"{len(parts['for good'])} stay; {len(problems)} problems")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
