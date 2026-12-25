#!/usr/bin/env python3
"""Refuse a direct link to a function that a strategy may leave out.

The library asks a strategy for optional functions, for example
``strategy_declares_bar_magnifier``. It looks each one up by name and falls back
to a weak reference. On Linux a weak reference that nothing defines is a null
pointer. The linker of macOS refuses it, so a strategy that leaves the function
out would not link there. ``PF_LINKED`` in ``src/strategy_module_symbol.hpp``
leaves the reference out on macOS.

Reads the C++ files under the named directories (``include`` and ``src``),
without comments and strings. Exits 1 with ``file:line`` diagnostics for

* a weak declaration that is not made with ``PF_WEAK_STRATEGY_EXPORT``. A weak
  function with its body in the same place is no such reference: it is there;
* a function declared with ``PF_WEAK_STRATEGY_EXPORT`` that is used outside
  ``PF_LINKED(...)``, a ``decltype`` or a declaration;

and for directories without such a declaration, because the check then read the
wrong files. Exits 0 otherwise.
"""
from __future__ import annotations

import argparse
from pathlib import Path
import re
import sys
from typing import Sequence

ROOT = Path(__file__).resolve().parent.parent
DIRECTORIES = ('include', 'src')
SUFFIXES = ('.h', '.hpp', '.c', '.cpp', '.inc')
MACRO = 'PF_WEAK_STRATEGY_EXPORT'
_BLANK = re.compile(r'R"([^()\\\s"]{0,16})\(.*?\)\1"|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\''
                    r'|//[^\n]*|/\*.*?\*/', re.S)
_DIRECTIVE = re.compile(r'^[ \t]*#(?:[^\n]*\\\n)*[^\n]*', re.M)
_WEAK = re.compile(r'__attribute__\s*\(\((?:[^()]|\([^()]*\))*\bweak(?:_import)?\b'
                   r'|\bgnu::weak\b|^[ \t]*#[ \t]*pragma[ \t]+weak\b', re.M)
# A body behind the attribute, in front of any semicolon or default value.
_BODY = re.compile(r'\S[^;={}]*\{')
_FUNCTION = re.compile(r'([A-Za-z_]\w*)\s*\(')
_ALLOWED = re.compile(r'(?:\bPF_LINKED\s*\(|\bdecltype\s*\(\s*&)\s*(?:(?:\w+\s*)?::\s*)*$')
# What stands in front of a declared name: words and at last a type. A statement
# that calls the function has nothing there, or one of these keywords.
_TYPE = re.compile(r'(?:[\w\[\]]+\s+)*(?:::)?(?:\w+::)*\w+(?:\s*[*&]|\s)\s*')
_NO_TYPE = frozenset(('co_await', 'co_return', 'co_yield', 'delete', 'do', 'else', 'return', 'throw'))


def _spaces(match: re.Match) -> str:
    return re.sub(r'[^\n]', ' ', match[0])


def code_only(text: str) -> str:
    """The text with comments and literals blanked; every line keeps its number."""
    return _BLANK.sub(_spaces, text)


def without_directives(code: str) -> str:
    """The code with its preprocessor lines blanked."""
    return _DIRECTIVE.sub(_spaces, code)


def statement_start(code: str, at: int) -> int:
    return max(code.rfind(mark, 0, at) for mark in ';{}') + 1


def weak_names(code: str) -> set[str]:
    """The functions that a file declares with the macro."""
    declared = (_FUNCTION.search(code, statement_start(code, match.start()), match.start())
                for match in re.finditer(rf'\b{MACRO}\b', code))
    return {match[1] for match in declared if match}


def is_declaration(code: str, at: int) -> bool:
    """Whether the name at this place is declared: a type, the name, its arguments, a semicolon."""
    before = code[statement_start(code, at):at].lstrip()
    after = re.compile(r'\w+\s*\([^(){};]*\)[^(){};]*;').match(code, at)
    return bool(after and _TYPE.fullmatch(before) and not _NO_TYPE.intersection(before.split()))


def findings(root: Path, directories: Sequence[str] = DIRECTORIES) -> list[str]:
    """Every finding as "path:line: words"."""
    files = {path: code_only(path.read_text(encoding='utf-8'))
             for directory in directories for path in sorted((root / directory).rglob('*'))
             if path.suffix in SUFFIXES and path.is_file()}
    plain = {path: without_directives(code) for path, code in files.items()}
    names = {name for code in plain.values() for name in weak_names(code)}
    if not names:
        return [f'{root}: no function is declared with {MACRO} under {", ".join(directories)}']
    found = []

    def report(path: Path, at: int, words: str) -> None:
        line = files[path].count('\n', 0, at) + 1
        found.append(f'{path.relative_to(root).as_posix()}:{line}: {words}: a strategy that leaves the '
                     'function out does not link on macOS')

    uses = re.compile(r'\b(?:' + '|'.join(sorted(names)) + r')\b')
    for path, code in files.items():
        if not re.search(rf'^[ \t]*#[ \t]*define[ \t]+{MACRO}\b', code, re.M):
            for match in _WEAK.finditer(code):
                if not _BODY.match(plain[path], match.start()):
                    report(path, match.start(), f'a weak declaration without {MACRO}')
        for match in uses.finditer(plain[path]):
            before = plain[path][max(0, match.start() - 200):match.start()]
            if not _ALLOWED.search(before) and not is_declaration(plain[path], match.start()):
                report(path, match.start(), f'{match[0]} is used outside PF_LINKED(...)')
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
        print('weak strategy names: every optional function of a strategy is linked through PF_LINKED')
    return 1 if found else 0


if __name__ == '__main__':
    raise SystemExit(main())
