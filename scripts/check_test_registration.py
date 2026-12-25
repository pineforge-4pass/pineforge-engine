#!/usr/bin/env python3
"""Name every test source that no test of a build profile in CI runs.

A C or C++ source (tests/**/test_*.c, test_*.cpp) counts as run when it is on the
test lists, in a library, or in a program that a test row starts or hands on, and
when such a source includes it. To build a program is not enough: a program
test_* that no row starts is named too, whatever its sources are called. A Python
or shell test counts as run when a CMake command, the preflight stages, the
verifier or a workflow names it, or when a discovery run covers its directory. A
CMake block that needs PINEFORGE_BUILD_CORPUS_STRATEGIES does not count: no build
profile sets it. Private fixtures that are not in the public tree are not asked
for.

scripts/unregistered_tests.txt lists the known exceptions. A line starting with
"reason:" holds for the paths below it. A listed test that is run after all, or
that is gone, is printed as a note. A listed header is one that only private
tests include: nothing in the public tree asks for it, so it has to be there.

Exit 0 when every other test source is run and every listed header is there, 1
when not, 2 when an input cannot be read.
"""
from __future__ import annotations

import argparse
from collections.abc import Iterator
from pathlib import Path
import posixpath
import re
import sys

from check_abi_pin_guard import NotCompared

ROOT = Path(__file__).resolve().parent.parent
PREFIX = 'test registration: '
LIST_PATH = 'scripts/unregistered_tests.txt'
PRIVATE_PATHS = 'tests/private_fixture_paths.txt'
MAIN_CMAKE = 'tests/CMakeLists.txt'
# Each file that registers tests, with the directory its relative paths start in.
OTHER_CMAKE = (('runner/CMakeLists.txt', 'runner'),
               ('examples/native/CMakeLists.txt', 'examples/native'))
LANE_GLOB = 'tests/lanes.d/*.cmake'
PREFLIGHT = 'scripts/ci_preflight.py'
RUNNERS = (PREFLIGHT, 'scripts/ci_verify.py')
WORKFLOW_GLOBS = ('.github/workflows/*.yml', '.github/workflows/*.yaml')
# Preflight collects these by pattern, so it names none of them.
HARNESS_PATTERN = 'run_json_*_test.py'
TEST_GLOBS = (
    'tests/**/test_*.c', 'tests/**/test_*.cpp', 'tests/**/test_*.py', 'tests/**/test_*.sh',
    'scripts/**/test_*.py', 'docker/*_test.py', 'benchmarks/tests/test_*.py',
)
INCLUDE = re.compile(r'^[ \t]*#[ \t]*include[ \t]+"([^"]+)"', re.MULTILINE)
WORD = re.compile(r'[A-Za-z0-9_]+')
TARGET_FILE = re.compile(r'\$<TARGET_FILE:([^>]+)>')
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


def parse_cmake_commands(text: str, path: str, *,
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


def _read(root: Path, path: str) -> str:
    return (root / path).read_text(encoding='utf-8', errors='replace')


def _relative(root: Path, found: Path) -> str:
    return found.relative_to(root).as_posix()


def _mode(args: list[str]) -> str:
    """'on': a profile takes the block; 'other': only the kernel-only profile,
    so its list edits are not applied; 'off': no profile takes it."""
    upper = [item.upper() for item in args]
    if len(upper) == 1 and upper[0] in ('FALSE', 'OFF', '0'):
        return 'off'
    for index, word in enumerate(upper):
        if word == 'PINEFORGE_BUILD_CORPUS_STRATEGIES' and upper[index - 1:index] != ['NOT']:
            return 'off'
    if upper == ['NOT', 'PINEFORGE_BUILD_SOURCE_LAYER']:
        return 'other'
    return 'on'


def _active_commands(text: str, path: str) -> Iterator[tuple[str, list[str], bool]]:
    """(command, arguments, apply list edits) for what some profile runs."""
    bodies = 0
    stack: list[tuple[str, bool]] = []
    for command, args in parse_cmake_commands(text, path):
        if command in ('function', 'macro'):
            bodies += 1
        elif command in ('endfunction', 'endmacro'):
            bodies -= 1
        elif command == 'if':
            mode = _mode(args)
            stack.append((mode, mode == 'on'))
        elif command in ('elseif', 'else') and stack:
            _, taken = stack.pop()
            if taken:
                mode = 'other'
            else:
                mode = _mode(args) if command == 'elseif' else 'on'
            stack.append((mode, taken or mode == 'on'))
        elif command == 'endif' and stack:
            stack.pop()
        elif all(mode != 'off' for mode, _ in stack):
            # A function body names tests too; its list edits are the caller's.
            yield command, args, not bodies and all(mode == 'on' for mode, _ in stack)


def _resolve(item: str, base: str) -> str:
    for prefix, directory in (('${CMAKE_CURRENT_SOURCE_DIR}/', base),
                              ('${PROJECT_SOURCE_DIR}/', ''),
                              ('${CMAKE_SOURCE_DIR}/', '')):
        if item.startswith(prefix):
            item, base = item[len(prefix):], directory
            break
    return posixpath.normpath(posixpath.join(base, item))


def _loop(args: list[str], variables: dict[str, list[str]]) -> tuple[str, list[str]]:
    """The variable of a foreach and the values it takes."""
    values = args[1:]
    if values[:2] == ['IN', 'LISTS']:
        values = ['${' + name + '}' for name in values[2:]]
    elif values[:2] == ['IN', 'ITEMS']:
        values = values[2:]
    return '${' + args[0] + '}', _expand_args(values, variables)


def _calls(args: list[str], loops: list[tuple[str, list[str]]],
           variables: dict[str, list[str]]) -> list[list[str]]:
    """The arguments of a command, once for each value of the loops around it. A
    variable that the build files do not tell stays as it is written."""
    def passes(calls: list[list[str]]) -> list[list[str]]:
        for name, values in loops:
            calls = [[item.replace(name, value) for item in call] for call in calls
                     for value in (any(name in item for item in call) and values) or [name]]
        return calls

    return passes([[part for item in call for part in _expand_args([item], variables) or [item]]
                   for call in passes([args])])


def _started(call: list[str]) -> set[str]:
    """The programs that a test row starts or hands on."""
    first = call.index('COMMAND') + 1 if 'COMMAND' in call else 1
    return {*call[first:first + 1], *(name for item in call for name in TARGET_FILE.findall(item))}


def read_cmake(root: Path) -> tuple[set[str], set[str], list[str], dict[str, tuple[str, set[str]]]]:
    """(sources of the tests, words in CMake commands, discovered directories,
    programs without a test row with their CMake file and sources)."""
    files = [(MAIN_CMAKE, 'tests')]
    files += [(_relative(root, lane), 'tests') for lane in sorted(root.glob(LANE_GLOB))]
    files += [(path, base) for path, base in OTHER_CMAKE if (root / path).is_file()]
    variables: dict[str, list[str]] = {}
    programs: dict[str, tuple[str, set[str]]] = {}
    started: set[str] = set()
    compiled: set[str] = set()
    words: set[str] = set()
    discovered: list[str] = []
    for path, base in files:
        loops: list[tuple[str, list[str]]] = []
        for command, args, edits in _active_commands(_read(root, path), path):
            words.update(WORD.findall(' '.join(args)))
            if command == 'foreach' and args:
                loops.append(_loop(args, variables))
            elif command == 'endforeach' and loops:
                loops.pop()
            elif command == 'set' and args and edits:
                values = args[1:]
                if 'CACHE' in values:
                    values = values[:values.index('CACHE')]
                variables[args[0]] = _expand_args(values, variables)
            elif command == 'list' and len(args) >= 2 and edits:
                action, name = args[0].upper(), args[1]
                values = _expand_args(args[2:], variables)
                if action == 'APPEND':
                    variables.setdefault(name, []).extend(values)
                elif action == 'REMOVE_ITEM':
                    variables[name] = [item for item in variables.get(name, ())
                                       if item not in set(values)]
            elif command == 'pineforge_add_unit_test' and args:
                compiled.update(f'tests/{name}.cpp'
                                for name in _expand_args(args[:1], variables))
            elif command in ('add_executable', 'add_library', 'target_sources'):
                for name, *parts in _calls(args, loops, variables):
                    sources = {_resolve(part, base) for part in parts
                               if part.endswith(('.c', '.cpp'))}
                    if command == 'add_executable' or name in programs:
                        programs.setdefault(name, (path, set()))[1].update(sources)
                    else:
                        compiled.update(sources)
            elif command in ('add_test', 'pineforge_add_twin_test'):
                for call in _calls(args, loops, variables):
                    started.update(_started(call))
                if 'discover' in args and '-s' in args[:-1]:
                    discovered.append(_resolve(args[args.index('-s') + 1], ''))
    if 'TEST_SOURCES' not in variables:
        raise NotCompared(f'{MAIN_CMAKE}: no set(TEST_SOURCES ...) found')
    registered = variables['TEST_SOURCES'] + variables.get('_pf_private_fixture_rows', [])
    compiled.update(f'tests/{name}.cpp' for name in registered)
    idle = {name: built for name, built in programs.items() if name not in started}
    compiled.update(*(sources for name, (_, sources) in programs.items() if name in started))
    return compiled, words, discovered, idle


def with_includes(root: Path, compiled: set[str]) -> set[str]:
    """The compiled sources and every file of the tree they include."""
    seen = set(compiled)
    queue = list(compiled)
    while queue:
        current = queue.pop()
        if not (root / current).is_file():
            continue
        for name in INCLUDE.findall(_read(root, current)):
            for base in (posixpath.dirname(current), 'tests'):
                path = posixpath.normpath(posixpath.join(base, name))
                if (root / path).is_file():
                    if path not in seen:
                        seen.add(path)
                        queue.append(path)
                    break
    return seen


def private_paths(root: Path) -> tuple[set[str], tuple[str, ...]]:
    files: set[str] = set()
    directories: list[str] = []
    if (root / PRIVATE_PATHS).is_file():
        for line in _read(root, PRIVATE_PATHS).splitlines():
            kind, _, value = line.partition(' ')
            if kind == 'F':
                files.add(value.strip())
            elif kind == 'D':
                directories.append(value.strip().rstrip('/') + '/')
    return files, tuple(directories)


def source_files(root: Path) -> list[str]:
    files, directories = private_paths(root)
    found = {_relative(root, path) for pattern in TEST_GLOBS for path in root.glob(pattern)
             if path.is_file()}
    return sorted(path for path in found
                  if path not in files and not path.startswith(directories))


def run_sources(root: Path, sources: list[str]) -> tuple[set[str], dict[str, tuple[str, set[str]]]]:
    """(the sources that are run, the programs without a test row)."""
    compiled, words, discovered, idle = read_cmake(root)
    compiled = with_includes(root, compiled)
    harness = False
    texts = [root / path for path in RUNNERS]
    texts += [path for pattern in WORKFLOW_GLOBS for path in root.glob(pattern)]
    for text_path in texts:
        if not text_path.is_file():
            continue
        preflight = _relative(root, text_path) == PREFLIGHT
        for line in text_path.read_text(encoding='utf-8', errors='replace').splitlines():
            if line.lstrip().startswith('#'):
                continue
            words.update(WORD.findall(line))
            harness = harness or (preflight and HARNESS_PATTERN in line)
    run: set[str] = set()
    for path in sources:
        directory, name = posixpath.split(path)
        if name.endswith(('.c', '.cpp')):
            if path in compiled:
                run.add(path)
        elif (posixpath.splitext(name)[0] in words or directory in discovered
              or (harness and directory == 'docker' and name.startswith('run_json_'))):
            run.add(path)
    return run, idle


def read_exceptions(root: Path) -> dict[str, str]:
    entries: dict[str, str] = {}
    reason = ''
    for number, line in enumerate(_read(root, LIST_PATH).splitlines(), 1):
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        if line.startswith('reason:'):
            reason = line[len('reason:'):].strip()
            continue
        if not reason:
            raise NotCompared(f'{LIST_PATH}:{number}: {line} has no reason above it')
        if line in entries:
            raise NotCompared(f'{LIST_PATH}:{number}: {line} is listed twice')
        entries[line] = reason
    return entries


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--root', type=Path, default=ROOT)
    args = parser.parse_args(argv)
    try:
        root = args.root.resolve()
        sources = source_files(root)
        if not sources:
            raise NotCompared('no test source found')
        run, idle = run_sources(root, sources)
        listed = read_exceptions(root)
    except (NotCompared, OSError) as error:
        print(f'{PREFIX}NOT COMPARED: {error}', file=sys.stderr)
        return 2
    missing = [path for path in sources if path not in run and path not in listed]
    headers = {path for path in listed if path.endswith('.hpp')}
    gone = sorted(path for path in headers if not (root / path).is_file())
    for path in sorted(set(listed) - headers):
        if path not in sources:
            print(f'{PREFIX}note {path}: listed, but the tree has no such test source')
        elif path in run:
            print(f'{PREFIX}note {path}: listed, but it is run')
    for path in missing:
        built = sorted(name for name, (_, parts) in idle.items() if path in parts)
        why = (f'no test row starts {", ".join(built)}, the program built from it,' if built
               else 'no build profile in CI runs it')
        print(f'{PREFIX}FAIL {path}: {why} and {LIST_PATH} does not list it')
    for path in gone:
        print(f'{PREFIX}FAIL {path}: private tests include it, and the tree has no such file')
    # A program whose sources tell nothing: other names, or run in another program.
    told = {*missing, *listed}
    bare = sorted(name for name, (_, parts) in idle.items()
                  if name.startswith('test_') and not parts & told)
    for name in bare:
        print(f'{PREFIX}FAIL {idle[name][0]}: no test row starts the program {name}')
    print(f'{PREFIX}sources={len(sources)} run={len(run)} listed={len(listed)} '
          f'missing={len(missing) + len(bare)}')
    return 1 if missing or gone or bare else 0


if __name__ == '__main__':
    sys.exit(main())
