#!/usr/bin/env python3
"""Refuse a test registration that the kernel-only build cannot link.

With PINEFORGE_BUILD_SOURCE_LAYER=OFF the library holds the kernel alone.
tests/CMakeLists.txt then drops every name of TEST_SOURCES whose source reaches
a header of the Pine layer (pineforge/source/ or pineforge/compat/pine/). That
filter does not see a registration that stands behind it: the files in
tests/lanes.d and the rest of tests/CMakeLists.txt. Such a test needs
if(PINEFORGE_BUILD_SOURCE_LAYER) around it; without it the default profiles
build it and only the kernel profile fails, at its link.

This check reads the registrations as text and follows the quoted includes of
each test source, as the filter does. It configures and builds nothing. It does
not see a test that includes nothing of the Pine layer and still calls into it;
the kernel profile of scripts/ci_verify.py does.

Exit 0 when no registration has to be repaired, 1 when one has, 2 when an input
cannot be read or no registration is found.
"""
from __future__ import annotations

import argparse
from collections.abc import Iterator
from pathlib import Path
import re
import sys

from check_abi_pin_guard import NotCompared
from check_retired_test_sources import parse_cmake_commands

ROOT = Path(__file__).resolve().parent.parent
PREFIX = 'kernel registrations: '
MAIN_CMAKE = 'tests/CMakeLists.txt'
LANE_GLOB = 'tests/lanes.d/*.cmake'
OPTION = 'PINEFORGE_BUILD_SOURCE_LAYER'
# Builds that a developer asks for by name; no profile of scripts/ci_verify.py sets them.
OPT_IN = ('PINEFORGE_LAB_ONLY_TESTS', 'PINEFORGE_VALUE_INVALID_FIXTURES')
ABSENT_ROWS = '_PF_KERNEL_ABSENT_ROWS'
# Tests that include a header of the layer, need nothing of its library and run in the kernel
# profile. A name here has to reach the layer still; the tests of this script ask for it.
LINK_ALONE = ('test_cr559_map_capacity_resident', 'test_cr559_map_capacity_prefix')
UNIT_TEST = 'pineforge_add_unit_test'
DIRECTIVE = re.compile(r'^[ \t]*#[ \t]*(include|ifdef|ifndef|if|endif)\b')
PINE_LAYER = re.compile(r'pineforge/(?:source|compat/pine)/')
QUOTED = re.compile(r'"([^"]+)"')
CURE = f'put the registration between if({OPTION}) and endif()'


def left_out(condition: list[str]) -> bool:
    """True when the kernel profile never reads the block of this if()."""
    words = [word.upper() for word in condition]
    if 'OR' in words:
        return False
    if any(word in (OPTION, *OPT_IN) and words[index - 1:index] != ['NOT']
           for index, word in enumerate(words)):
        return True
    # if(NOT <row> IN_LIST _pf_kernel_absent_rows): the private rows of the main file.
    return any(words[index] == 'NOT' and words[index + 2:index + 4] == ['IN_LIST', ABSENT_ROWS]
               for index in range(len(words)))


def refuses_source_layer(condition: list[str]) -> bool:
    """True for if(NOT PINEFORGE_BUILD_SOURCE_LAYER), alone."""
    return [word.upper() for word in condition] == ['NOT', OPTION]


def registrations(text: str, path: str) -> Iterator[tuple[str, list[str], bool]]:
    """(target, source names, inside such a block) of each registration in a file.

    In tests/CMakeLists.txt only what stands behind the filter counts. A name
    with a variable in it comes from a list that is read elsewhere.
    """
    blocks: list[tuple[bool, bool]] = []  # (this branch needs the layer, its else() does)
    inside_function = 0
    counting = path != MAIN_CMAKE
    left_early = False
    for command, args in parse_cmake_commands(text, path):
        if command in ('function', 'macro'):
            inside_function += 1
        elif command in ('endfunction', 'endmacro'):
            inside_function -= 1
        if inside_function:
            continue
        if command == 'if':
            blocks.append((left_out(args), refuses_source_layer(args)))
        elif command == 'elseif' and blocks:
            blocks[-1] = (left_out(args), False)
        elif command == 'else' and blocks:
            blocks[-1] = (blocks[-1][1], False)
        elif command == 'endif' and blocks:
            blocks.pop()
        elif command == 'return' and len(blocks) == 1 and blocks[0][1]:
            left_early = True
        elif command == 'list' and args[:2] == ['REMOVE_ITEM', 'TEST_SOURCES'] and any(
                refuses for _, refuses in blocks):
            counting = True  # the filter itself: what follows is not filtered any more
        elif command in (UNIT_TEST, 'add_executable') and counting and args and '${' not in args[0]:
            names = [args[0] + '.cpp'] if command == UNIT_TEST else [
                word for word in args[1:] if word.endswith(('.cpp', '.c'))]
            yield args[0], names, left_early or any(needs for needs, _ in blocks)


def certain_includes(text: str) -> Iterator[tuple[int, str]]:
    """(line number, line) of each include outside every #if.

    One inside an #if belongs to a program that asks for it with a macro. An
    include guard around a whole header is no such condition.
    """
    lines, depth = text.splitlines(), 0
    for number, line in enumerate(lines, 1):
        directive = DIRECTIVE.match(line)
        if directive is None:
            continue
        word = directive.group(1)
        if word in ('if', 'ifdef', 'ifndef'):
            following = lines[number].split() if number < len(lines) else []
            guard = depth == 0 and word == 'ifndef' and following[:2] == ['#define', *line.split()[1:2]]
            depth += 0 if guard else 1
        elif word == 'endif':
            depth = max(0, depth - 1)
        elif word == 'include' and depth == 0:
            yield number, line


def pine_layer_include(source: Path) -> tuple[Path, int, str] | None:
    """(file, line number, line) of the first include that reaches the Pine layer."""
    pending, seen = [source], set()
    while pending:
        current = pending.pop(0)
        if current in seen or not current.is_file():
            continue
        seen.add(current)
        for number, line in certain_includes(current.read_text(encoding='utf-8', errors='replace')):
            if PINE_LAYER.search(line):
                return current, number, line.strip()
            quoted = QUOTED.search(line)
            if quoted:
                pending.append((current.parent / quoted.group(1)).resolve())
    return None


def line_of(text: str, target: str) -> int:
    """The line on which the registration of this target begins."""
    found = re.search(rf'(?m)^[ \t]*(?:{UNIT_TEST}|add_executable)[ \t]*\([ \t\r\n]*{re.escape(target)}\b',
                      text)
    return text.count('\n', 0, found.start()) + 1 if found else 1


def judge(root: Path) -> int:
    files = [root / MAIN_CMAKE, *sorted(root.glob(LANE_GLOB))]
    read = guarded = 0
    findings = []
    for file in files:
        path = file.relative_to(root).as_posix()
        try:
            text = file.read_text(encoding='utf-8')
        except (OSError, UnicodeDecodeError) as error:
            raise NotCompared(f'{path}: {error}') from error
        for target, names, inside in registrations(text, path):
            read += 1
            if inside:
                guarded += 1
                continue
            for name in names:
                reached = pine_layer_include((root / 'tests' / name).resolve())
                if reached and target not in LINK_ALONE:
                    where, number, line = reached
                    where = where.relative_to(root.resolve()).as_posix()
                    findings.append(
                        f'{path}:{line_of(text, target)}: {target} reaches the Pine layer '
                        f'({where}:{number}: {line}), and the kernel-only build has none to '
                        f'link; {CURE}')
                    break
    if not read:
        raise NotCompared(f'no registration found behind the filter of {MAIN_CMAKE} and in {LANE_GLOB}')
    for finding in findings:
        print(f'{PREFIX}FAIL {finding}')
    print(f'{PREFIX}{read} registrations read, {guarded} left out of the kernel profile, '
          f'{len(findings)} to repair')
    return 1 if findings else 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--root', type=Path, default=ROOT, help='the checkout to read')
    args = parser.parse_args(argv)
    try:
        return judge(args.root)
    except NotCompared as error:
        print(f'{PREFIX}NOT COMPARED {error}')
        return 2


if __name__ == '__main__':
    sys.exit(main())
