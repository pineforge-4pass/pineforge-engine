#!/usr/bin/env python3
"""Refuse changes that add lines to a retired C++ test source file.

tests/CMakeLists.txt retires legacy test sources by listing them in
L3A_LEGACY_OWNER_TEST_SOURCES (minus the kept behavioral tests cut back out of
that list) and cutting them, plus direct owner-seam probes, from TEST_SOURCES
with list(REMOVE_ITEM TEST_SOURCES ...). Files still in the source list or
registered directly by the main file or its included fragments are live.

The range comes from scripts/check_abi_pin_guard.py (find_range): a pull
request or push event, else PINEFORGE_DOC_REVERT_BASE, else the merge base with
origin/main or main.

Exit 0 when no retired test file gained lines, 1 when one did, 2 when the range
or its CMake input cannot be read or parsed, 77 outside a pull request or push event
when HEAD is already contained in its base.
"""
from __future__ import annotations

import argparse
from collections.abc import Callable, Iterable, Iterator
import os
from pathlib import Path
import re
import sys

from check_abi_pin_guard import NotCompared, Range, find_range, git
from git_main_base import MAIN_TIP_NOTICE

ROOT = Path(__file__).resolve().parent.parent
CMAKE_PATH = 'tests/CMakeLists.txt'
REGISTRATION_DIR = 'tests/lanes.d'
REGISTRATION_GLOB = '${CMAKE_CURRENT_SOURCE_DIR}/lanes.d/*.cmake'
PREFIX = 'retired test sources: '
CMD_NAME = re.compile(r'[A-Za-z_][A-Za-z0-9_]*')
BRACKET_OPEN = re.compile(r'\[(=*)\[')
VAR_REF = re.compile(r'^\$\{([A-Za-z0-9_]+)\}$')


def _read_bracket(text: str, start: int, path: str, label: str) -> tuple[str, int]:
    match = BRACKET_OPEN.match(text, start)
    if match is None:
        raise NotCompared(f'{path}: malformed {label} at offset {start}')
    closer = ']' + match.group(1) + ']'
    end = text.find(closer, match.end())
    if end < 0:
        raise NotCompared(f'{path}: unclosed {label}')
    return text[match.end():end], end + len(closer)


def _skip_comment(text: str, i: int, path: str) -> int:
    if BRACKET_OPEN.match(text, i + 1) is not None:
        _, next_i = _read_bracket(text, i + 1, path, 'bracket comment')
        return next_i
    newline = text.find('\n', i)
    return len(text) if newline < 0 else newline + 1


def _read_quoted(text: str, i: int, path: str) -> tuple[str, int]:
    buf: list[str] = []
    n = len(text)
    i += 1
    while i < n:
        ch = text[i]
        if ch == '\\' and i + 1 < n:
            nxt = text[i + 1]
            if nxt == '\n':
                i += 2
            elif nxt == '\r' and i + 2 < n and text[i + 2] == '\n':
                i += 3
            else:
                buf.append(nxt)
                i += 2
        elif ch == '"':
            return ''.join(buf), i + 1
        else:
            buf.append(ch)
            i += 1
    raise NotCompared(f'{path}: unclosed string literal')


def _read_unquoted(text: str, i: int, path: str) -> tuple[str, int]:
    buf: list[str] = []
    n = len(text)
    while i < n and text[i] not in ' \t\r\n()#':
        ch = text[i]
        if ch == '\\' and i + 1 < n:
            buf.append(text[i + 1])
            i += 2
        elif ch == '"':
            part, i = _read_quoted(text, i, path)
            buf.append('"')
            buf.append(part)
            buf.append('"')
        else:
            buf.append(ch)
            i += 1
    return ''.join(buf), i


def parse_cmake_commands(text: str, path: str = CMAKE_PATH, *,
                         lines: list[int] | None = None) -> list[tuple[str, list[str]]]:
    """Tokenize (lowercase_name, args) pairs, optionally recording their starting lines."""
    commands: list[tuple[str, list[str]]] = []
    previous, line = 0, 1
    i = 0
    n = len(text)
    while i < n:
        while i < n and text[i] in ' \t\r\n':
            i += 1
        if i >= n:
            break
        if text[i] == '#':
            i = _skip_comment(text, i, path)
            continue
        match = CMD_NAME.match(text, i)
        if match is None:
            raise NotCompared(f'{path}: unexpected token at offset {i}')
        if lines is not None:
            line += text.count('\n', previous, i)
            previous = i
            lines.append(line)
        cmd = match.group(0).lower()
        i = match.end()
        while i < n and text[i] in ' \t':
            i += 1
        if i >= n or text[i] != '(':
            raise NotCompared(f'{path}: expected "(" after {cmd}')
        i += 1
        depth = 1
        args: list[str] = []
        while i < n and depth > 0:
            while i < n and text[i] in ' \t\r\n':
                i += 1
            if i >= n:
                break
            ch = text[i]
            if ch == '#':
                i = _skip_comment(text, i, path)
                continue
            if ch == ')':
                depth -= 1
                i += 1
                if depth > 0:
                    args.append(')')
                continue
            if ch == '(':
                depth += 1
                i += 1
                args.append('(')
                continue
            if ch == '"':
                value, i = _read_quoted(text, i, path)
                args.append(value)
                continue
            if ch == '[' and BRACKET_OPEN.match(text, i) is not None:
                value, i = _read_bracket(text, i, path, 'bracket argument')
                args.append(value)
                continue
            value, i = _read_unquoted(text, i, path)
            args.append(value)
        if depth != 0:
            raise NotCompared(f'{path}: unclosed "(" in {cmd}')
        commands.append((cmd, args))
    return commands


def _expand_args(args: list[str], variables: dict[str, list[str]]) -> list[str]:
    expanded: list[str] = []
    for arg in args:
        match = VAR_REF.fullmatch(arg)
        if match is not None:
            expanded.extend(variables.get(match.group(1), ()))
        elif ';' in arg and not arg.startswith('$<'):
            expanded.extend(part for part in arg.split(';') if part)
        else:
            expanded.append(arg)
    return expanded


def _condition_active(args: list[str]) -> bool:
    upper = [item.upper() for item in args]
    if upper == ['NOT', 'PINEFORGE_BUILD_SOURCE_LAYER']:
        return False
    if len(upper) == 1 and upper[0] in ('FALSE', 'OFF', '0'):
        return False
    return True


def _active_cmake_commands(text: str, path: str) -> Iterator[tuple[str, list[str]]]:
    def_depth = 0
    if_stack: list[tuple[bool, bool]] = []

    for cmd, args in parse_cmake_commands(text, path):
        if cmd in ('function', 'macro'):
            def_depth += 1
            continue
        if cmd in ('endfunction', 'endmacro'):
            def_depth -= 1
            if def_depth < 0:
                raise NotCompared(f'{path}: unmatched {cmd}')
            continue
        if def_depth > 0:
            continue

        if cmd == 'if':
            cond = _condition_active(args)
            if_stack.append((cond, cond))
            continue
        if cmd == 'elseif':
            if not if_stack:
                raise NotCompared(f'{path}: unmatched elseif')
            _, taken = if_stack.pop()
            if taken:
                if_stack.append((False, True))
            else:
                cond = _condition_active(args)
                if_stack.append((cond, cond))
            continue
        if cmd == 'else':
            if not if_stack:
                raise NotCompared(f'{path}: unmatched else')
            _, taken = if_stack.pop()
            if_stack.append((not taken, True))
            continue
        if cmd == 'endif':
            if not if_stack:
                raise NotCompared(f'{path}: unmatched endif')
            if_stack.pop()
            continue

        if all(flag for flag, _ in if_stack):
            yield cmd, args

    if def_depth != 0 or if_stack:
        raise NotCompared(f'{path}: unbalanced CMake block')


def _commands_with_registrations(
    text: str, path: str, read_registrations: Callable[[], Iterable[tuple[str, str]]],
) -> Iterator[tuple[str, list[str]]]:
    commands = _active_cmake_commands(text, path)
    registration_list = None
    for cmd, args in commands:
        if cmd == 'file' and args[:1] == ['GLOB'] and REGISTRATION_GLOB in args[2:]:
            if args[2:] not in ([REGISTRATION_GLOB], ['CONFIGURE_DEPENDS', REGISTRATION_GLOB]):
                raise NotCompared(f'{path}: unsupported test registration glob')
            registration_list = args[1]
        elif cmd == 'foreach' and args[1:] == ['IN', 'LISTS', registration_list]:
            ref = '${' + args[0] + '}'
            if (next(commands, None) != ('include', [ref])
                    or next(commands, None) != ('endforeach', [])):
                raise NotCompared(f'{path}: unsupported test registration include loop')
            for fragment_path, fragment_text in read_registrations():
                yield from _active_cmake_commands(fragment_text, fragment_path)
        elif cmd == 'list' and args[1:2] == [registration_list]:
            # The reader supplies the same lexical order as the CMake sort.
            if args != ['SORT', registration_list]:
                raise NotCompared(f'{path}: unsupported change to test registration list')
        elif cmd in ('set', 'unset') and args[:1] == [registration_list]:
            raise NotCompared(f'{path}: unsupported change to test registration list')
        else:
            yield cmd, args


def evaluate_test_sources(
    text: str, path: str = CMAKE_PATH, *,
    read_registrations: Callable[[], Iterable[tuple[str, str]]] = tuple,
) -> tuple[frozenset[str], frozenset[str]]:
    """Evaluate the main file and its ordered fragments in one variable scope."""
    variables: dict[str, list[str]] = {}
    cut_from_test_sources: set[str] = set()
    direct_registered: set[str] = set()

    for cmd, args in _commands_with_registrations(text, path, read_registrations):
        if cmd == 'set' and args and '$' not in args[0]:
            name = args[0]
            raw_values = args[1:]
            if raw_values and raw_values[-1] == 'PARENT_SCOPE':
                raw_values = raw_values[:-1]
            if 'CACHE' in raw_values:
                raw_values = raw_values[:raw_values.index('CACHE')]
            variables[name] = _expand_args(raw_values, variables)
        elif cmd == 'list' and len(args) >= 2 and '$' not in args[1]:
            action = args[0].upper()
            name = args[1]
            values = _expand_args(args[2:], variables)
            if action == 'APPEND':
                variables.setdefault(name, []).extend(values)
            elif action == 'PREPEND':
                variables[name] = values + variables.get(name, [])
            elif action == 'REMOVE_ITEM':
                to_cut = set(values)
                variables[name] = [item for item in variables.get(name, ())
                                   if item not in to_cut]
                if name == 'TEST_SOURCES':
                    cut_from_test_sources |= to_cut
            elif action == 'REMOVE_DUPLICATES':
                variables[name] = list(dict.fromkeys(variables.get(name, ())))
        elif cmd == 'pineforge_add_unit_test' and args:
            names = _expand_args(args[:1], variables)
            if names and '$' not in names[0]:
                direct_registered.add(names[0])
        elif cmd == 'add_executable' and args:
            if '$' not in args[0]:
                direct_registered.add(args[0])
            for item in args[1:]:
                if '$' not in item and item.endswith('.cpp'):
                    direct_registered.add(Path(item).stem)

    if 'TEST_SOURCES' not in variables:
        raise NotCompared(f'{path}: no set(TEST_SOURCES ...) found')

    registered = (
        set(variables['TEST_SOURCES'])
        | direct_registered
        | set(variables.get('_pf_private_fixture_rows', ()))
    )
    retired = cut_from_test_sources - registered
    return frozenset(retired), frozenset(registered)


def live_twins(stem: str, registered: frozenset[str]) -> list[str]:
    """Registered tests/*.cpp files whose stem is `stem` plus `_` and a suffix."""
    prefix = stem + '_'
    return [f'tests/{candidate}.cpp' for candidate in sorted(registered)
            if candidate.startswith(prefix)]


def read_cmake_at(root: Path, commit: str, path: str = CMAKE_PATH) -> str:
    try:
        raw = git(root, 'show', f'{commit}:{path}')
    except NotCompared as error:
        raise NotCompared(f'{path} at {commit[:12]} cannot be read: {error}') from error
    try:
        return raw.decode('utf-8')
    except UnicodeDecodeError as error:
        raise NotCompared(f'{path} at {commit[:12]} is not valid UTF-8: {error}') from error


def read_registrations_at(root: Path, commit: str) -> Iterator[tuple[str, str]]:
    """Read the committed glob matches in lexical order, without following links."""
    tree = git(root, 'ls-tree', '-z', commit, '--', REGISTRATION_DIR)
    if not tree:
        return  # A glob with no matches is valid.
    if not tree.startswith(b'040000 tree '):
        raise NotCompared(f'{REGISTRATION_DIR} at {commit[:12]} is not a directory')
    raw = git(root, 'ls-tree', '-z', f'{commit}:{REGISTRATION_DIR}')
    for entry in sorted(raw.split(b'\0'), key=lambda row: row.partition(b'\t')[2]):
        if not entry:
            continue
        metadata, tab, name = entry.partition(b'\t')
        if not tab:
            raise NotCompared(f'{REGISTRATION_DIR} at {commit[:12]} has an unreadable tree entry')
        if not name.endswith(b'.cmake'):
            continue
        path = f'{REGISTRATION_DIR}/{os.fsdecode(name)}'
        if metadata.split(b' ', 1)[0] not in (b'100644', b'100755'):
            raise NotCompared(f'{path} at {commit[:12]} is not a regular file')
        yield path, read_cmake_at(root, commit, path)


def added_test_files(root: Path, base: str, head: str) -> list[tuple[str, int | None]]:
    """Return (path, added_lines_or_None_for_binary) for tests/ files gaining content."""
    raw = git(root, 'diff', '--numstat', '-z', '--no-renames', '--no-ext-diff',
              base, head, '--', 'tests/')
    results: list[tuple[str, int | None]] = []
    for entry in raw.split(b'\0'):
        if not entry:
            continue
        parts = entry.split(b'\t', 2)
        if len(parts) != 3:
            raise NotCompared(f'git diff --numstat gave an unreadable row for '
                              f'{base[:12]}..{head[:12]}')
        added_raw, _, path_raw = parts
        path = os.fsdecode(path_raw)
        if added_raw == b'-':
            if git(root, 'ls-tree', '-z', head, '--', path):
                results.append((path, None))
        elif added_raw.isdigit():
            added = int(added_raw)
            if added > 0:
                results.append((path, added))
        else:
            raise NotCompared(f'git diff --numstat gave an unreadable count for {path}')
    return results


def judge(root: Path, found: Range) -> int:
    cmake_text = read_cmake_at(root, found.head)
    retired, registered = evaluate_test_sources(
        cmake_text, read_registrations=lambda: read_registrations_at(root, found.head))
    retired_files = {f'tests/{stem}.cpp': stem for stem in retired}
    print(f'{PREFIX}range base={found.tip} head={found.head} '
          f'merge_base={found.merge_base} from={found.label}')
    print(f'{PREFIX}cmake={CMAKE_PATH} retired={len(retired)} registered={len(registered)}')
    findings: list[str] = []
    for path, added in sorted(added_test_files(root, found.merge_base, found.head),
                              key=lambda item: item[0]):
        stem = retired_files.get(path)
        if stem is None:
            continue
        desc = f'{added} line(s) added' if added is not None else 'binary content changed'
        twins = live_twins(stem, registered)
        if twins:
            twin_note = 'live twin: ' + ', '.join(twins)
        else:
            twin_note = f'no live twin registered in {CMAKE_PATH}'
        findings.append(f'FAIL {path}: {desc} in a retired test file ({twin_note})')
    for finding in findings:
        print(PREFIX + finding)
    if findings:
        return 1
    print(f'{PREFIX}OK')
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--root', type=Path, default=ROOT)
    parser.add_argument('--base', help='judge from this commit (with --head)')
    parser.add_argument('--head', help='judge up to this commit (with --base)')
    args = parser.parse_args(argv)
    try:
        root = args.root.resolve()
        found = find_range(root, args.base, args.head)
        if found.merge_base == found.head:
            if found.bound:
                raise NotCompared(f'the range {found.tip[:12]}..{found.head[:12]} from '
                                  f'{found.label} holds no commit')
            print(MAIN_TIP_NOTICE)
            print(f'{PREFIX}NOT COMPARED: {found.head} is contained in its base '
                  f'({found.label}); no range to judge in this run')
            return 77
        return judge(root, found)
    except NotCompared as error:
        print(f'{PREFIX}NOT COMPARED: {error}', file=sys.stderr)
        return 2


if __name__ == '__main__':
    sys.exit(main())
